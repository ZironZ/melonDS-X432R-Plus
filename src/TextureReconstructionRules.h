// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "RendererSettings.h"
namespace melonDS::TextureReconstruction {
constexpr bool ColorSuppliesAlpha(RendererSettings::GLScaleAlgorithm rgb,RendererSettings::TextureAlpha alpha)
{
    using RGB=RendererSettings::GLScaleAlgorithm;using A=RendererSettings::TextureAlpha;
    return (rgb==RGB::NNEDI3&&alpha==A::NNEDI3)||
        (rgb==RGB::XBRZ&&(alpha==A::XBRZ||alpha==A::Bilinear))||
        (rgb==RGB::Spline36&&(alpha==A::Spline36||alpha==A::Bilinear));
}
}
