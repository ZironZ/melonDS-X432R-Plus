// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanNativeReconstruction.h"

#include "VulkanNNEDI3.h"
#include "VulkanArtCNN.h"
#include "VulkanCuNNy.h"
#include "VulkanArtworkFilter.h"

namespace melonDS
{

bool VulkanNativeReconstruction::Supports(RendererSettings::GLScaleAlgorithm algorithm)
{
    return algorithm == RendererSettings::GLScaleAlgorithm::NNEDI3 ||
           RendererSettings::IsGLArtCNNAlgorithm(algorithm) ||
           RendererSettings::IsGLCuNNyAlgorithm(algorithm);
}

bool VulkanNativeReconstruction::SupportsArtwork(RendererSettings::GLScaleAlgorithm algorithm)
{return Supports(algorithm)||algorithm==RendererSettings::GLScaleAlgorithm::XBRZ||algorithm==RendererSettings::GLScaleAlgorithm::Spline36;}

bool VulkanNativeReconstruction::SupportsArtworkAlpha(RendererSettings::GLScaleAlgorithm algorithm)
{
    return algorithm==RendererSettings::GLScaleAlgorithm::NNEDI3 ||
           algorithm==RendererSettings::GLScaleAlgorithm::XBRZ ||
           algorithm==RendererSettings::GLScaleAlgorithm::Spline36;
}

const char* VulkanNativeReconstruction::Name(RendererSettings::GLScaleAlgorithm algorithm)
{
    switch (algorithm)
    {
    case RendererSettings::GLScaleAlgorithm::Spline36: return "Spline36";
    case RendererSettings::GLScaleAlgorithm::XBRZ: return "xBRZ";
    case RendererSettings::GLScaleAlgorithm::NNEDI3: return "NNEDI3";
    case RendererSettings::GLScaleAlgorithm::ArtCNN: return "ArtCNN";
    case RendererSettings::GLScaleAlgorithm::ArtCNNDN: return "ArtCNN denoise";
    case RendererSettings::GLScaleAlgorithm::CuNNy4x32: return "CuNNy 4x32";
    default: return "unsupported";
    }
}

std::unique_ptr<VulkanNativeReconstruction> VulkanNativeReconstruction::Create(
    const Vulkan::Context& context, int scale, RendererSettings::GLScaleAlgorithm algorithm,const VulkanReconstructionSource& source)
{
    if(source.PremultipliedRGB&&(!source.Artwork||source.AlphaOnly||!source.PreserveAlpha||source.NativeLayerRGBA||
        source.NativeArtworkRGB||algorithm!=RendererSettings::GLScaleAlgorithm::NNEDI3))return {};
    if(source.NativeArtworkRGB){
        if(!source.Artwork||source.AlphaOnly||source.NativeLayerRGBA)return {};
        return std::make_unique<VulkanArtworkFilter>(context,scale,algorithm,source);
    }
    if (source.NativeLayerRGBA && (!source.Artwork || !source.PreserveAlpha || source.AlphaOnly)) return {};
    if(source.AlphaOnly && !SupportsArtworkAlpha(algorithm))return {};
    // Cached 2D Spline36 coverage retains GL's half-float intermediate. Direct
    // texture-alpha stores keep their existing separately qualified path.
    if(source.AlphaOnly && source.TextureRGBA8 && algorithm==RendererSettings::GLScaleAlgorithm::Spline36)return {};
    // Native-layer Spline36 has its own coverage/packing path. This analytic
    // Spline36 implementation is for cached artwork colors and coverage.
    if(source.Artwork&&(algorithm==RendererSettings::GLScaleAlgorithm::XBRZ||
        (algorithm==RendererSettings::GLScaleAlgorithm::Spline36&&!source.NativeLayerRGBA)))
        return std::make_unique<VulkanArtworkFilter>(context,scale,algorithm,source);
    if (algorithm == RendererSettings::GLScaleAlgorithm::NNEDI3)
        return std::make_unique<VulkanNNEDI3>(context, scale,source);
    if (RendererSettings::IsGLArtCNNAlgorithm(algorithm))
        return std::make_unique<VulkanArtCNN>(context, scale, algorithm == RendererSettings::GLScaleAlgorithm::ArtCNNDN,source);
    if (RendererSettings::IsGLCuNNyAlgorithm(algorithm))
        return std::make_unique<VulkanCuNNy>(context, scale,source.Width,source.Height,source.Layers,source.Artwork,
            source.DynamicViews||source.NativeLayerRGBA,source.NativeLayerRGBA);
    return {};
}

}
