// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "MovieDetector.h"
#include "VulkanTextureScaler.h"
#include <array>
#include <vector>

namespace melonDS
{
class VulkanMoviePresentation
{
public:
    VulkanMoviePresentation(const Vulkan::Context& context, int mode, u32 scale, bool gpuMask = false)
        : Mode(mode), Scale(scale), Context(context), GPUMask(gpuMask) {}
    ~VulkanMoviePresentation();
    MovieDetector Detector;
    const int Mode;
    const u32 Scale;
    std::array<bool,2> Ready{};
    void Reset();
    void BeginFrame(GPU& gpu);
    unsigned CompletedBanks = 0;
    std::array<MoviePicture,2> Bitmaps{};
    std::array<u32,2> BitmapBanks{};
    bool Select(u32 engine, MoviePicture picture, int source, const char* route);
    u32 LatchDirectDisplay(GPU& gpu, u32 bank, u32 screen, u32 line, u16 brightness);
    struct LayerSource
    {
        u32 Layer = 0, Bank = 0, Base = 0, Height = 0, Control = 0;
        bool VerifyScanout = false;
        u64 Generation = 0;
    };
    LayerSource LatchLayer(GPU& gpu, u32 engine);
    u32* Row(u32 screen, u32 y) { return Mask.data() + (screen*192+y)*256; }
    bool HasPixels() const { return Active[0] || Active[1]; }
    bool Render(u32 slot, VkDescriptorBufferInfo base, u32 frame);
    bool Render(u32 slot, VkDescriptorBufferInfo base, u32 frame, VkDescriptorBufferInfo gpuMask);
    u32 RenderOpaqueLCDs(VkDescriptorBufferInfo destination);
    u16* ObserveScanout(u32 engine, u32 screen, u32 line, u32 bank, u32 base, u64 generation);
    void ResolveScanout(GPU& gpu);
    bool Readback(u32 slot, void** top, void** bottom);
    bool Wait();
    VkDescriptorBufferInfo Output(u32 slot) const { return {Images[slot].Handle,0,Images[slot].Size}; }
private:
    bool RenderInto(u32 slot, VkDescriptorBufferInfo base, u32 frame, VkDescriptorBufferInfo destination, u32 screens,
                    VkDescriptorBufferInfo gpuMask = {});
    u32 Frame = 0;
    bool Init();
    struct Picture {
        std::unique_ptr<VulkanTextureScaler> Scaler;
        std::vector<u32> RGBA;
        u32 Width=0, Height=0;
        int Source=-1;
        u64 Generation=0;
        bool Dirty=false;
        const char* Route=nullptr;
    };
    const Vulkan::Context& Context;
    const bool GPUMask;
    static void StorePicture(Picture& surface, MoviePicture p, int source);
    std::array<Picture,2> Surfaces;
    struct ScanoutProof {
        std::vector<u16> Pixels;
        u32 Screen=0, Bank=0, Base=0, Rows=0;
        u64 Generation=0;
        bool Started=false, Eligible=false;
    };
    std::array<ScanoutProof,2> Scanout;
    std::array<bool,2> Active{};
    std::vector<u32> Mask;
    Vulkan::Buffer MaskUpload, Download;
    std::array<Vulkan::Buffer,2> Images{};
    VkDescriptorSetLayout SetLayout{};
    VkDescriptorPool Pool{};
    VkDescriptorSet Set{};
    VkPipelineLayout Layout{};
    VkPipeline Pipeline{};
    VkCommandBuffer Command{};
    VkFence Fence{};
    bool Pending=false, Failed=false;
};
}
