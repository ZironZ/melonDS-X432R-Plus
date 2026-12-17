// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "VulkanScanoutInput.h"
#include "VulkanScanoutShader.h"
#include "VulkanScanoutPass.h"
#include "VulkanArtworkReadback.h"

namespace melonDS::TestScenes
{
// Kernel fixture for cases that require explicit layer assignments, including
// combinations that no DS display mode can encode. Use the same descriptor
// bindings, row layout and command submission as the production renderer.
class ScanoutBatch
{
    using Input=VulkanScanoutLayout::FrameInput;
    const Vulkan::Context& Context;
    VulkanScanoutPipelines Pipelines;
    VulkanScanoutPass Pass;
    const u32 Scale;
public:
    ScanoutBatch(const Vulkan::Context& context,u32 scale):Context(context),Pipelines(context),Pass(Pipelines),Scale(scale){}
    bool Init(VulkanScanoutProgram program=VulkanScanoutProgram::CachedArtwork)
    {
        using namespace VulkanScanoutLayout;
        const auto bytes=(LCDWords+CaptureBytes/2)*Scale*Scale*sizeof(u32);
        if(!Pipelines.Init() || !Pass.Init({program},sizeof(Input),bytes))return false;
        auto& frame=*new(Pass.CaptureInputs())Input{};
        frame.Scale=frame.ArtworkScale=Scale;
        frame.Retain=1;
        frame.End=192;
        for(u32 y=0;y<192;++y)
        {
            auto& row=frame.Rows[y];
            row.Y=y;
            row.CaptureOffset=LCDWords+128*y;
            for(auto& engine:row.Engines)
            {
                engine.Mode=1;
                engine.WinRegs=~0u;
                for(auto& bg:engine.BG){bg.Type=NoBG;bg.Artwork=~0u;}
            }
        }
        return true;
    }
    Input& Frame(){return *static_cast<Input*>(Pass.CaptureInputs());}
    VkDescriptorBufferInfo DeviceInputs() const {return Pass.GetDeviceInputs();}
    bool Draw(VulkanScanoutPass::CaptureTransfers transfers={},VkImageView raster=VK_NULL_HANDLE)
    {
        const VkBufferCopy upload{0,0,sizeof(Input)};
        transfers.Upload=&upload;
        transfers.UploadCount=1;
        transfers.ScanoutRows=Frame().End-Frame().First;
        transfers.ScanoutPhases=Scale*Scale;
        return Pass.Submit(raster,transfers)&&Pass.Wait();
    }
    bool Seed(u32 bank,VkImageView raster,u32 lines=192)
    {
        using namespace VulkanScanoutLayout;
        auto& frame=Frame();
        frame.End=lines;
        for(u32 y=0;y<lines;++y){
            auto& row=frame.Rows[y];
            row.RasterEnabled=1;
            row.CaptureOffset=LCDWords+bank*32768+128*y;
            row.CaptureWidth=256;
            row.CaptureControl=(1u<<24)|(bank<<16)|(3u<<20);
        }
        if(!Draw({},raster))return false;
        for(u32 y=0;y<lines;++y){
            auto& row=frame.Rows[y];
            row.RasterEnabled=row.CaptureControl=row.CaptureWidth=0;
            row.CaptureOffset=LCDWords+128*y;
            frame.CaptureChunks[bank][y/16]|=3u<<(2*(y%16));
        }
        return true;
    }
    bool Read(u32 offset,u32 count,std::vector<u32>& pixels)
    {
        struct Product {
            VkDescriptorBufferInfo Source;
            void RecordUploads(VkCommandBuffer) {}
            VkDescriptorBufferInfo GetReconstructedInfo() const {return Source;}
        } product{Pass.GetOutput()};
        return (VkDeviceSize(offset)+count)*4<=product.Source.range &&
            ReadReconstructedArtwork(Context,product,offset,count,pixels);
    }
    // Capture memory is texel-major with all phases of a DS pixel adjacent.
    bool Capture(u32 lines,std::vector<u32>& pixels,u32 bank=0)
    {
        const u32 stride=256*Scale;
        std::vector<u32> raw;
        if(!Read((VulkanScanoutLayout::LCDWords+bank*65536)*Scale*Scale,
            stride*lines*Scale,raw))return false;
        pixels.resize(raw.size());
        for(u32 y=0;y<lines*Scale;++y)for(u32 x=0;x<stride;++x)
            pixels[y*stride+x]=raw[(((y/Scale)*256+x/Scale)*Scale+y%Scale)*Scale+x%Scale];
        return true;
    }
    bool LCD(u32 screen,std::vector<u32>& pixels)
    {
        const u32 area=VulkanScanoutLayout::Area*Scale*Scale;
        return Read(screen*area,area,pixels);
    }
};
}
