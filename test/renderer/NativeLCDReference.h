// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "GPU_Soft.h"
#include "GPU3D_Vulkan.h"
#include "VulkanSupport.h"

namespace melonDS
{
// Independent oracle for native LCD and VRAM comparisons only. Feed the CPU
// compositor the same raster so differences in 3D coverage cannot mask a
// scanout error. No presentation, window, or accelerated capture path.
class NativeLCDReference final : public SoftRenderer
{
    Vulkan::Context Context;
public:
    explicit NativeLCDReference(melonDS::NDS& nds) : SoftRenderer(nds, true)
    {
        Rend3D = std::make_unique<VulkanRenderer3D>(GPU.GPU3D, Context);
    }
    ~NativeLCDReference() override { Rend3D.reset(); }
    bool Init() override { return Context.Init() && Rend3D->Init(); }
    void SetRenderSettings(RendererSettings& settings) override
    {
        CapturePresentationFullPrecision = settings.VulkanFinalNativeUpscale;
        static_cast<VulkanRenderer3D&>(*Rend3D).SetRenderSettings(settings.ScaleFactor);
    }
    void PreSavestate() override {}
    void PostSavestate(SavestateBoundary boundary) override
    {
        if (boundary == SavestateBoundary::Load)
        {
            ResetCapturePresentation();
            Rend3D->RenderFrame();
        }
    }
};
}
