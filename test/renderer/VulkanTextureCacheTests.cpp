// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>
#include "GPU3D_Vulkan.h"
#include "VulkanScanoutProbe.h"
#include "NDS.h"
#include "VulkanTestScene.h"
#include "WideMelon.h"
using namespace melonDS;

namespace
{
bool Check(bool condition,const char* message)
{
    if(!condition)std::fprintf(stderr,"Vulkan texture cache: %s\n",message);
    return condition;
}

void WriteBank(GPU& gpu,u32 bank,u32 address,u16 value)
{
    std::memcpy(gpu.VRAM[bank]+address,&value,2);
    gpu.VRAMDirty[bank][address/512]=true;
}

bool Read(VulkanRenderer3D& renderer,std::vector<u32>& native,std::vector<u32>& scaled)
{
    const auto* pixels=renderer.ReadNativeRaster();
    if(!pixels)return false;
    native.assign(pixels,pixels+256*192);
    int width,height;
    return renderer.ReadRasterRGBA(width,height,scaled)&&width==512&&height==384;
}

bool TestNativeFrameReuse(Vulkan::Context& context)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    auto renderer=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context);
    if(!renderer->Init())return false;
    Vertex vertices[3]{};melonDS::Polygon polygon{};TestScenes::SetTriangle(gpu.GPU3D,polygon,vertices);
    for(auto& vertex:vertices)for(auto& color:vertex.FinalColor)color=511;
    gpu.GPU3D.RenderDispCnt=1;polygon.TexParam=4u<<26;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);
    for(u32 address=0;address<64;++address)gpu.VRAM_A[address]=1;
    gpu.VRAMDirty[0][0]=true;WriteBank(gpu,4,2,0x001F);
    std::vector<u32> expected;
    const auto read=[&](std::vector<u32>& pixels){const auto* p=renderer->ReadNativeRaster();
        if(!p)return false;pixels.assign(p,p+256*192);return true;};
    const auto compareForced=[&] {
        std::vector<u32> cached,forced;
        gpu.GPU3D.RenderFrameIdentical=true;renderer->RenderFrame();
        if(!read(cached))return false;
        gpu.GPU3D.RenderFrameIdentical=false;renderer->RenderFrame();
        return read(forced)&&Check(cached==forced,"reused/native invalidation differs from forced rendering");
    };
    renderer->RenderFrame();if(!read(expected))return false;
    const auto rendered=renderer->GetRasterFrameStats().Rendered;
    for(u32 i=0;i<4;++i){gpu.GPU3D.RenderFrameIdentical=true;renderer->RenderFrame();
        std::vector<u32> actual;if(!read(actual)||!Check(actual==expected,"unchanged native raster changed"))return false;}
    if(!Check(renderer->GetRasterFrameStats().Rendered==rendered&&renderer->GetRasterFrameStats().Reused==4,
        "unchanged native scenes must retain their raster instead of submitting again"))return false;
    // Guest geometry identity alone cannot validate palette, texture or mapping.
    WriteBank(gpu,4,2,0x03E0);if(!compareForced())return false;
    WriteBank(gpu,0,0,0x0202);WriteBank(gpu,4,4,0x7C00);if(!compareForced())return false;
    gpu.MapVRAM_AB(0,0x80);if(!compareForced())return false;
    gpu.MapVRAM_AB(0,0x83);if(!compareForced())return false;
    for(bool extend:{false,true})
    {
        WideMelon::ExtendWindows=extend;const auto before=renderer->GetRasterFrameStats().Reused;
        if(!compareForced()||!Check(renderer->GetRasterFrameStats().Reused==before,"changed widescreen geometry policy reused an old raster"))return false;
    }
    gpu.MapVRAM_CD(2,0x93);gpu.MapVRAM_CD(3,0x9B);
    gpu.GPU3D.RenderDispCnt|=1u<<14;gpu.GPU3D.RenderNumPolygons=0;
    gpu.GPU3D.RenderFrameIdentical=false;renderer->RenderFrame();
    WriteBank(gpu,2,0,0x801F);if(!compareForced())return false;
    WriteBank(gpu,2,0,0x83E0);if(!compareForced())return false;
    // A new GPU-only consumer needs a shader-readable product; switching back
    // must also keep the lazy CPU readback available.
    for(bool gpuPresentation:{true,false,true})
    {
        renderer->SetNativePresentationEnabled(gpuPresentation);
        if(!compareForced())return false;
    }
    renderer->Reset();if(!compareForced())return false;
    // The guest and presentation rasters have independent validity and counters.
    renderer->SetRenderSettings(2);gpu.GPU3D.RenderFrameIdentical=true;
    const auto reused=renderer->GetRasterFrameStats().Reused;
    for(u32 i=0;i<2;++i)renderer->RenderFrame();
    if (!Check(renderer->GetRasterFrameStats().Reused == reused, "guest raster reuse policy changed")) return false;
    const auto child = renderer->GetPresentationRasterFrameStats();
    std::vector<u32> retained, forced;
    int width, height;
    if (!renderer->ReadRasterRGBA(width, height, retained)) return false;
    gpu.GPU3D.RenderFrameIdentical = true;
    renderer->RenderFrame();
    const auto hit = renderer->GetPresentationRasterFrameStats();
    if (!Check(hit.Rendered == child.Rendered && hit.Reused == child.Reused + 1,
               "identical enhanced raster was submitted again")) return false;
    if (!renderer->ReadRasterRGBA(width, height, forced) || retained != forced) return false;
    gpu.GPU3D.RenderFrameIdentical = false;
    renderer->RenderFrame();
    return renderer->ReadRasterRGBA(width, height, forced) &&
           Check(renderer->GetPresentationRasterFrameStats().Rendered == hit.Rendered + 1 && retained == forced,
                 "forced enhanced redraw differs from retained image");
}

bool TestFilteredRasterReuse(Vulkan::Context& context)
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    auto renderer = std::make_unique<VulkanRenderer3D>(gpu.GPU3D, context);
    if (!renderer->Init()) return false;

    Vertex vertices[3] {};
    melonDS::Polygon polygon {};
    TestScenes::SetTriangle(gpu.GPU3D, polygon, vertices);
    for (auto& vertex : vertices)
        for (auto& color : vertex.FinalColor) color = 511;
    vertices[1].TexCoords[1] = vertices[2].TexCoords[0] = 8 * 16;
    gpu.GPU3D.RenderDispCnt = 1;
    polygon.TexParam = 4u << 26;
    gpu.MapVRAM_AB(0, 0x83);
    gpu.MapVRAM_E(4, 0x83);
    for (u32 i = 0; i < 64; ++i) gpu.VRAM_A[i] = (i / 8 + i) % 2 + 1;
    gpu.VRAMDirty[0][0] = true;
    WriteBank(gpu, 4, 2, 0x001F);
    WriteBank(gpu, 4, 4, 0x7C00);

    RendererSettings::TextureFilterSettings filter {};
    filter.Anisotropy = 4;
    filter.MipmapAlphaHandling = true;
    const auto settings = [&](bool scaleTextures = false) {
        renderer->SetRenderSettings(2, false, scaleTextures, RendererSettings::GLScaleAlgorithm::Spline36,
            RendererSettings::TextureAlpha::Bilinear, false, false, filter);
    };
    settings();
    const auto read = [&](std::vector<u32>& pixels) {
        int w, h;
        return renderer->ReadRasterRGBA(w, h, pixels) && w == 512 && h == 384;
    };
    std::vector<u32> image, forced;
    const auto frame = [&](bool reuse) {
        const auto before = renderer->GetPresentationRasterFrameStats();
        gpu.GPU3D.RenderFrameIdentical = true;
        renderer->RenderFrame();
        const auto after = renderer->GetPresentationRasterFrameStats();
        return read(image) && Check(after.Reused == before.Reused + reuse &&
            after.Rendered == before.Rendered + !reuse,
            reuse ? "unchanged filtered raster must be reused"
                  : "changed filtered raster inputs reused an old image");
    };
    const auto matchForced = [&] {
        gpu.GPU3D.RenderFrameIdentical = false;
        renderer->RenderFrame();
        return read(forced) && Check(forced == image, "filtered raster differs from a forced redraw");
    };

    if (!frame(false) || !Check(renderer->GetTextureCacheStats().MipUploads > 0,
        "filtered reuse fixture must sample a mipmapped texture")) return false;
    const auto first = image;
    const auto revision = renderer->GetScaledRasterImage()->Revision;
    if (!frame(true) || !Check(image == first && renderer->GetScaledRasterImage()->Revision == revision,
        "retaining a filtered raster changes its pixels or revision") || !matchForced()) return false;

    WriteBank(gpu, 4, 2, 0x03E0);
    if (!frame(false) || !Check(image != first, "palette write must reach the enhanced raster") ||
        !frame(true) || !matchForced()) return false;
    const auto second = image;
    WriteBank(gpu, 0, 0, 0x0202);
    if (!frame(false) || !Check(image != second, "texture write must reach the enhanced raster") ||
        !frame(true) || !matchForced()) return false;

    filter.Anisotropy = 2;
    settings();
    if (!frame(false) || !frame(true) || !matchForced()) return false;
    renderer->Reset();
    if (!frame(false) || !frame(true) || !matchForced()) return false;

    // The guest scene stays fixed while a deferred product replaces the
    // unscaled fallback. That replacement must invalidate the raster once.
    renderer->SetDeferredTextureScaling(true);
    settings(true);
    if (!frame(false)) return false;
    const auto promotions = renderer->GetTextureCacheStats().Promotions;
    bool reusedFallback = false, promoted = false;
    for (int i = 0; i < 16 && !promoted; ++i)
    {
        const auto before = renderer->GetPresentationRasterFrameStats();
        gpu.GPU3D.RenderFrameIdentical = true;
        renderer->RenderFrame();
        const auto after = renderer->GetPresentationRasterFrameStats();
        promoted = renderer->GetTextureCacheStats().Promotions > promotions;
        if (promoted && !Check(after.Rendered == before.Rendered + 1 && after.Reused == before.Reused,
            "deferred promotion must invalidate the raster without a guest write")) return false;
        if (!promoted) reusedFallback |= after.Reused == before.Reused + 1;
    }
    if (!Check(reusedFallback && promoted, "deferred fixture must reuse the fallback and promote later") ||
        !read(image) || !matchForced()) return false;
    return frame(true);
}

bool TestDependencies(Vulkan::Context& context, bool filtered = false,
                      RendererSettings::GLScaleAlgorithm model=RendererSettings::GLScaleAlgorithm::Spline36)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    auto rendererStorage=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context);
    auto& renderer=*rendererStorage;
    if(!renderer.Init())return false;
    renderer.SetRenderSettings(2, false, filtered,model);
    const u32 revisions = filtered ? 2 : 1;
    Vertex vertices[3]{};melonDS::Polygon polygon{};TestScenes::SetTriangle(gpu.GPU3D,polygon,vertices);
    for(auto& vertex:vertices)for(auto& color:vertex.FinalColor)color=511;
    gpu.GPU3D.RenderDispCnt=1;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_AB(1,0x8B);gpu.MapVRAM_E(4,0x83);
    for(u32 address=0;address<128;address+=2)WriteBank(gpu,0,address,0x801F);
    polygon.TexParam=7u<<26;
    std::vector<u32> native,scaled,beforeNative,beforeScaled;
    const auto frame=[&] {renderer.RenderFrame();return Read(renderer,native,scaled);};
    if(!frame())return false;
    beforeNative=native;beforeScaled=scaled;
    if(!Check(renderer.GetTextureCacheStats().QueuedUploads>0,
        "texture dependency fixture exercises independently queued uploads before immediate native/enhanced readback"))return false;
    if(!Check(renderer.GetTextureCacheStats().Uploads==1*revisions,"native and enhanced texture resources rebuild only on cache misses"))return false;
    for(u32 change=0;change<4;++change)
    {
        if(change==1)WriteBank(gpu,0,0x10000,0xFFFF); // unrelated texture block
        if(change==2)WriteBank(gpu,4,0x4000,0x7FFF); // bitmap has no palette dependency
        if(change==3)WriteBank(gpu,0,0,0x801F); // identical dirty rewrite
        if(!frame()||!Check(native==beforeNative&&scaled==beforeScaled,"unrelated or identical writes change raster pixels")||
           !Check(renderer.GetTextureCacheStats().Uploads==1*revisions,"unaffected texture is unnecessarily decoded/uploaded"))return false;
    }
    WriteBank(gpu,0,0,0x83E0);
    if(!frame()||!Check(native!=beforeNative&&scaled!=beforeScaled,"changed texture data remains stale")||
       !Check(renderer.GetTextureCacheStats().Uploads==2*revisions,"a changed source rebuilds exactly once for both rasters"))return false;
    polygon.TexParam|=1u<<16;
    if(!frame()||!Check(renderer.GetTextureCacheStats().Uploads==2*revisions,"sampling flags must not duplicate encoded source storage"))return false;

    // Mapping changes invalidate logical source bytes even without a write to
    // the newly mapped bank during this frame.
    beforeNative=native;beforeScaled=scaled;
    for(u32 address=0;address<128;address+=2)WriteBank(gpu,1,address,0xFC00);
    gpu.MapVRAM_AB(0,0x80);gpu.MapVRAM_AB(1,0x83);
    if(!frame()||!Check(native!=beforeNative&&scaled!=beforeScaled&&renderer.GetTextureCacheStats().Uploads==3*revisions,
        "texture-bank remapping must replace cached logical source bytes"))return false;
    gpu.MapVRAM_AB(1,0x8B);gpu.MapVRAM_AB(0,0x83);
    if(!frame()||!Check(native==beforeNative&&scaled==beforeScaled&&renderer.GetTextureCacheStats().Uploads==4*revisions,
        "restoring a bank mapping must restore the original source"))return false;

    // An indexed source depends on its own palette blocks, independently of
    // unrelated palette animation and of other native texture formats.
    polygon.TexParam=(4u<<26)|0x20;
    for(u32 address=0x100;address<0x140;++address)gpu.VRAM_A[address]=1;
    gpu.VRAMDirty[0][0]=true;
    WriteBank(gpu,4,2,0x7C00);
    if(!frame())return false;
    const auto uploads=renderer.GetTextureCacheStats().Uploads;
    beforeNative=native;beforeScaled=scaled;
    WriteBank(gpu,4,0x4000,0x1234);
    if(!frame()||!Check(native==beforeNative&&scaled==beforeScaled&&renderer.GetTextureCacheStats().Uploads==uploads,
        "unrelated palette memory invalidates an indexed source"))return false;
    WriteBank(gpu,4,2,0x03E0);
    if(!frame()||!Check(native!=beforeNative&&scaled!=beforeScaled&&renderer.GetTextureCacheStats().Uploads==uploads+revisions,
        "used palette changes must rebuild an indexed source"))return false;

    {
        // Restore a previous palette both before and after changing its index plane.
        polygon.TexParam = (3u << 26) | 0x20;
        for (u32 i = 0; i < 32; i += 2) WriteBank(gpu, 0, 0x100 + i, 0x1111);
        WriteBank(gpu, 4, 2, 0x7C00);
        WriteBank(gpu, 4, 4, 0x001F);
        if (!frame()) return false;
        beforeNative = native;
        beforeScaled = scaled;
        const auto first = renderer.GetTextureCacheStats().Uploads;
        WriteBank(gpu, 4, 2, 0x03E0);
        if (!frame() || !Check(native != beforeNative && scaled != beforeScaled &&
            renderer.GetTextureCacheStats().Uploads == first + revisions, "new palette must change both rasters")) return false;
        WriteBank(gpu, 4, 2, 0x7C00);
        if (!frame() || !Check(native == beforeNative && scaled == beforeScaled &&
            renderer.GetTextureCacheStats().Uploads == first + revisions, "restored palette must reuse its uploaded image")) return false;
        for (u32 i = 0; i < 32; i += 2) WriteBank(gpu, 0, 0x100 + i, 0x2222);
        WriteBank(gpu, 4, 2, 0x03E0);
        if (!frame() || !Check(native != beforeNative && scaled != beforeScaled &&
            renderer.GetTextureCacheStats().Uploads == first + 2 * revisions, "changed indices must select a different image")) return false;
        if (!filtered)
        {
            for (u32 i = 0; i < 32; i += 2) WriteBank(gpu, 0, 0x100 + i, 0x1111);
            WriteBank(gpu, 4, 2, 0x7C00);
            if (!frame() || !Check(native == beforeNative && scaled == beforeScaled &&
                renderer.GetTextureCacheStats().Uploads == first + 2,
                "restoring both indices and palette must reuse the original native image")) return false;
        }
    }

    // Compressed texels and their slot-1 descriptors have separate ranges.
    polygon.TexParam=(5u<<26)|0x200;
    for(u32 address=0x1000;address<0x1010;address+=2)WriteBank(gpu,0,address,0);
    for(u32 address=0x800;address<0x808;address+=2)WriteBank(gpu,1,address,0);
    WriteBank(gpu,4,0,0x001F);WriteBank(gpu,4,4,0x7C00);
    if(!frame())return false;
    const auto compressedUploads=renderer.GetTextureCacheStats().Uploads;
    beforeNative=native;beforeScaled=scaled;
    WriteBank(gpu,4,0x4000,0x4567);
    if(!frame()||!Check(native==beforeNative&&scaled==beforeScaled&&renderer.GetTextureCacheStats().Uploads==compressedUploads,
        "unselected compressed-palette blocks must retain the texture"))return false;
    WriteBank(gpu,4,0,0x03E0);
    if(!frame()||!Check(native!=beforeNative&&scaled!=beforeScaled&&renderer.GetTextureCacheStats().Uploads==compressedUploads+revisions,
        "descriptor-selected palette changes must rebuild compressed sources"))return false;
    beforeNative=native;beforeScaled=scaled;
    WriteBank(gpu,1,0x10000,0xFFFF);
    if(!frame()||!Check(native==beforeNative&&scaled==beforeScaled&&renderer.GetTextureCacheStats().Uploads==compressedUploads+revisions,
        "unrelated slot-1 writes invalidate a compressed texture"))return false;
    WriteBank(gpu,1,0x800,1);
    if(!frame()||!Check(native!=beforeNative&&scaled!=beforeScaled&&renderer.GetTextureCacheStats().Uploads==compressedUploads+2*revisions,
        "changed compressed descriptors remain stale"))return false;
    beforeNative=native;beforeScaled=scaled;
    renderer.Reset();
    if(!frame()||!Check(native==beforeNative&&scaled==beforeScaled&&renderer.GetTextureCacheStats().Uploads==1*revisions,
        "reset must rebuild from current memory even without fresh dirty flags"))return false;
    std::puts("Texture cache: bitmap/indexed/compressed dependencies, identical writes, both raster grids and reset passed");
    return true;
}

bool TestImageRanges()
{
    using Pool = VulkanTextureImagePool;
    Pool::FreeRanges ranges;
    Pool::Slice a, b, c, hole;
    if (!Check(ranges.Take(7, 1, a) && ranges.Take(64, 256, b) &&
               ranges.Take(128, 512, c) && b.Offset == 256 && c.Offset == 512,
               "image offsets obey alignment")) return false;
    if (!Check(ranges.Take(128, 64, hole) && hole.Offset == 64,
               "alignment padding remains available")) return false;
    ranges.Return(b);
    ranges.Return(a);
    ranges.Return(c);
    if (!Check(!ranges.Empty() && !ranges.Take(Pool::BlockSize, 1, b),
               "a live allocation prevents whole block reuse")) return false;
    ranges.Return(hole);
    return Check(ranges.Empty() && ranges.Take(Pool::BlockSize, 1, b) &&
                 !ranges.Take(1, 1, a), "free ranges coalesce in both directions");
}

VKAPI_ATTR VkResult VKAPI_CALL RejectBlock(VkDevice device, const VkMemoryAllocateInfo* info,
    const VkAllocationCallbacks* callbacks, VkDeviceMemory* memory)
{
    if (!info->pNext) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    return vkAllocateMemory(device, info, callbacks, memory);
}

VKAPI_ATTR VkResult VKAPI_CALL RejectAllocation(VkDevice, const VkMemoryAllocateInfo*,
    const VkAllocationCallbacks*, VkDeviceMemory*)
{
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

bool TestImagePressure(Vulkan::Context& context)
{
    VulkanTextureImagePool first, second;
    VulkanTextureImagePool::Slice slice;
    auto device = context.GetDevice();
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {16, 16, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage image = VK_NULL_HANDLE;
    if (vkCreateImage(device, &info, nullptr, &image) != VK_SUCCESS) return false;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    const bool failed = !first.Allocate(context, image, memory, slice, RejectAllocation) &&
        !memory && !first.Counters.Reserved && !first.Counters.Used && first.Counters.Failures;
    // A device that explicitly prefers dedicated memory goes there directly.
    const bool allocated = second.Allocate(context, image, memory, slice, RejectBlock);
    const bool bound = allocated && !slice.Pooled && second.Counters.Dedicated == 1 &&
        second.Counters.Reserved == slice.Bytes && !first.Counters.Reserved &&
        vkBindImageMemory(device, image, memory, slice.Offset) == VK_SUCCESS;
    vkDestroyImage(device, image, nullptr);
    if (allocated) second.Release(device, memory, slice);
    return Check(failed && bound && !second.Counters.Used && !second.Counters.Reserved,
                 "failed block allocation falls back without leaking between instances");
}

#ifdef _WIN32
PFN_vkAllocateMemory realAllocateMemory;
VKAPI_ATTR VkResult VKAPI_CALL RefuseLargeTextureOnce(VkDevice device, const VkMemoryAllocateInfo* info,
    const VkAllocationCallbacks* callbacks, VkDeviceMemory* memory)
{
    if (info->pNext && info->allocationSize >= 4 * 1024 * 1024)
    {
        vkAllocateMemory = realAllocateMemory;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    return realAllocateMemory(device, info, callbacks, memory);
}
#endif

bool TestUploadBatch(Vulkan::Context& context)
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.MapVRAM_AB(0, 0x83);
    gpu.MapVRAM_E(4, 0x83);
    for (u32 address = 0; address < 256; address += 2)
        WriteBank(gpu, 0, address, address < 128 ? 0x801F : 0x83E0);
    WriteBank(gpu, 4, 0, 0x7C00);

    // Two small RGBA uploads fit together. A 1024x1024 indexed texture
    // needs the entire 4 MiB workspace, forcing a flush before reuse.
    Vertex vertices[3][3] {};
    melonDS::Polygon polygons[3] {};
    for (u32 i = 0; i < 3; ++i)
    {
        TestScenes::SetTriangle(gpu.GPU3D, polygons[i], vertices[i]);
        for (auto& v : vertices[i])
        {
            for (auto& color : v.FinalColor) color = 511;
            v.FinalPosition[0] += 72 * i;
            v.HiresPosition[0] += 72 * i * 16;
        }
        polygons[i].TexParam = i < 2 ? (7u << 26) | (16u * i)
                                     : (2u << 26) | (7u << 23) | (7u << 20) | 32u;
        gpu.GPU3D.RenderPolygonRAM[i] = &polygons[i];
    }
    gpu.GPU3D.RenderPolygonRAM[0] = &polygons[0];
    gpu.GPU3D.RenderNumPolygons = 3;
    gpu.GPU3D.RenderDispCnt = 1;
    auto renderer = std::make_unique<VulkanRenderer3D>(gpu.GPU3D, context);
    if (!renderer->Init()) return false;
    renderer->RenderFrame();
    const auto* pixels = renderer->ReadNativeRaster();
    if (!pixels) return false;
    const auto stats = renderer->GetTextureCacheStats();
    if (!Check(stats.ImageMemory.Used > 0 && stats.ImageMemory.Reserved >= stats.ImageMemory.Used,
               "backing storage covers live texture images")) return false;
    if (!Check(stats.QueuedUploads == 3 && stats.UploadSubmissions == 2,
               "CPU textures must batch until staging capacity is exhausted")) return false;
    for (u32 i = 0; i < 3; ++i)
        if (!Check((pixels[36 * 256 + 32 + 72 * i] & 0xFFFFFFu) == (63u << (8 * i)),
                   "staging offsets or rollover corrupted a texture")) return false;

#ifdef _WIN32
    // The Windows loader exposes the allocation entry point. Fail only a
    // dedicated image after the previous large texture becomes reclaimable.
    gpu.GPU3D.RenderFrameIdentical = false;
    gpu.GPU3D.RenderNumPolygons = 2;
    renderer->RenderFrame();
    if (!renderer->ReadNativeRaster()) return false;
    polygons[2].TexParam += 32;
    gpu.GPU3D.RenderNumPolygons = 3;
    realAllocateMemory = vkAllocateMemory;
    vkAllocateMemory = RefuseLargeTextureOnce;
    renderer->RenderFrame();
    vkAllocateMemory = realAllocateMemory;
    pixels = renderer->ReadNativeRaster();
    const auto recovered = renderer->GetTextureCacheStats();
    if (!Check(pixels && recovered.RecoveryRetries == 1 && recovered.Evictions == 1 &&
               recovered.Entries == 3, "failed image allocation retries after releasing the cold result")) return false;
    for (u32 i = 0; i < 3; ++i)
        if (!Check((pixels[36 * 256 + 32 + 72 * i] & 0xFFFFFFu) == (63u << (8 * i)),
                   "memory recovery corrupted a prepared draw")) return false;
#endif

    // Invalidate red while only green is needed. Retain its image briefly
    // for compatible uploads, then give the storage back after inactivity.
    WriteBank(gpu, 0, 0, 0x801e);
    gpu.GPU3D.RenderFrameIdentical = false;
    gpu.GPU3D.RenderNumPolygons = 1;
    gpu.GPU3D.RenderPolygonRAM[0] = &polygons[1];
    renderer->RenderFrame();
    if (!renderer->ReadNativeRaster() ||
        !Check(renderer->GetTextureCacheStats().RecycledTexels > 0, "retire a spare after invalidation")) return false;
    for (unsigned i = 0; i < 2 * TextureIdleFrames; ++i) renderer->RenderFrame();
    if (!renderer->ReadNativeRaster() ||
        !Check(!renderer->GetTextureCacheStats().RecycledTexels, "release idle spare texture images")) return false;
    gpu.GPU3D.RenderPolygonRAM[0] = &polygons[0];

    // Two independent sources must survive reuse of the same scaler and
    // alpha-aware mip buffers in a single submission.
    gpu.GPU3D.RenderNumPolygons = 2;
    RendererSettings::TextureFilterSettings filter{};
    filter.Anisotropy = 2;
    filter.MipmapAlphaHandling = true;
    for (auto algorithm : {RendererSettings::GLScaleAlgorithm::Spline36,
                           RendererSettings::GLScaleAlgorithm::NNEDI3})
    {
        renderer->SetRenderSettings(2, false, true, algorithm,
            RendererSettings::TextureAlpha::Bilinear, false, false, filter);
        WriteBank(gpu, 0, 126, 0);
        WriteBank(gpu, 0, 254, 0);
        const auto before = renderer->GetTextureCacheStats().ScaledAppends;
        renderer->RenderFrame();
        int width, height;
        std::vector<u32> raster;
        if (!renderer->ReadRasterRGBA(width, height, raster) || width != 512 || height != 384 ||
            !Check(renderer->GetTextureCacheStats().ScaledAppends > before,
                   "compatible scaled uploads must share a submission")) return false;
        const auto red = raster[72 * width + 64] & 0xffffff;
        const auto green = raster[72 * width + 208] & 0xffffff;
        if (!Check((red & 255) > ((red >> 8) & 255) && ((green >> 8) & 255) > (green & 255),
                   "batched 2x sources lost their individual colors")) return false;
    }
    return true;
}

bool TestBudget(Vulkan::Context& context)
{
    for(u32 scale:{1u,2u,3u,4u})
    {
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    gpu.MapVRAM_AB(0,0x83);
    for(u32 address=0;address<256;address+=2)WriteBank(gpu,0,address,address<128?0x801F:0x83E0);
    Vertex vertices[2][3]{};melonDS::Polygon polygons[2]{};
    for(u32 i=0;i<2;++i)
    {
        TestScenes::SetTriangle(gpu.GPU3D,polygons[i],vertices[i]);
        for(auto& vertex:vertices[i])for(auto& color:vertex.FinalColor)color=511;
        polygons[i].TexParam=(7u<<26)|(i*16);
        gpu.GPU3D.RenderPolygonRAM[i]=&polygons[i];
    }
    gpu.GPU3D.RenderPolygonRAM[0]=&polygons[0];
    gpu.GPU3D.RenderNumPolygons=2;gpu.GPU3D.RenderDispCnt=1;
    auto referenceStorage=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context);
    auto limitedStorage=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context,VulkanRenderer3D::TextureCacheLimits{64,1});
    auto& reference=*referenceStorage;auto& limited=*limitedStorage;
    if(!reference.Init()||!limited.Init())return false;
    reference.SetRenderSettings(scale);limited.SetRenderSettings(scale);
    reference.RenderFrame();
    int width,height;std::vector<u32> expected,actual;
    if(!reference.ReadRasterRGBA(width,height,expected))return false;
    const auto* referenceNative=reference.ReadNativeRaster();
    if(!referenceNative)return false;
    const std::vector<u32> expectedNative(referenceNative,referenceNative+256*192);
    // Enhanced game rendering still needs the exact native CPU product. Its
    // pre-recorded readback must retire before the CPU sees ReadbackReady.
    limited.SetNativePresentationEnabled(scale==1);
    limited.RenderFrame();
    if(!Check(limited.GetRasterFrameStats().Deferred==1,"native raster blocked before its consumer"))return false;
    const auto* actualNative=limited.ReadNativeRaster();
    if(!Check(actualNative&&std::equal(expectedNative.begin(),expectedNative.end(),actualNative),
        "queued native readback exposed incomplete or changed pixels"))return false;
    if(!limited.ReadRasterRGBA(width,height,actual)||!Check(actual==expected,"cache pressure changes the current frame")||
       !Check(limited.GetTextureCacheStats().Uploads==2&&limited.GetTextureCacheStats().Entries==2&&
              limited.GetTextureCacheStats().Evictions==0,"retention limits must protect every texture in a prepared frame"))return false;
    gpu.GPU3D.RenderNumPolygons=1;
    reference.RenderFrame();
    if(!reference.ReadRasterRGBA(width,height,expected))return false;
    // Queue another frame without a CPU readback of the previous child. The
    // owner must wait before shared uploads/eviction and must not skip a child.
    limited.RenderFrame();
    limited.RenderFrame();
    if(!limited.ReadRasterRGBA(width,height,actual)||!Check(actual==expected,"queued enhanced frame differs from completed reference")||
        !Check(scale==1||limited.GetPresentationRasterFrameStats().Rendered==3,"pending enhanced child was skipped")||
        !Check(limited.GetRasterFrameStats().Deferred==3,"subsequent native raster unexpectedly blocked" )||
        !Check(limited.GetTextureCacheStats().Entries==1&&
        limited.GetTextureCacheStats().Evictions==1,"unused previous-frame textures retire after the working set shrinks"))return false;
    limited.RenderFrame();
    limited.Reset(); // Reset must retire a queued child before freeing inputs.
    limited.RenderFrame();
    if(!limited.ReadRasterRGBA(width,height,actual)||!Check(actual==expected,"reset of queued child changes pixels"))return false;
    }
    std::puts("Texture cache: 1x/2x/3x/4x live working set, queued child reuse/eviction and pending reset passed");
    return true;
}

bool TestQueuedCaptureInputRetirement()
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    Vertex vertices[3]{};melonDS::Polygon polygon{};TestScenes::SetTriangle(gpu.GPU3D,polygon,vertices);
    gpu.GPU3D.RenderPolygonRAM[0]=&polygon;gpu.GPU3D.RenderNumPolygons=1;gpu.GPU3D.RenderDispCnt=1;
    auto renderer=std::make_unique<VulkanScanoutRenderer>(*nds);
    if(!renderer->Init())return false;
    RendererSettings settings{};settings.ScaleFactor=2;settings.VulkanHighResolutionCapture=true;
    renderer->SetRenderSettings(settings);
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+0x20000);
    renderer->Start3DRendering();
    if(!Check(VulkanScanoutProbe::Raster(*renderer).GetPresentationRasterFrameStats().Rendered==1,"capture-input lifetime fixture skipped the queued raster"))return false;
    // Capture products are an external input of the 3D renderer, not owned by
    // its texture cache. Retire their raster readers at all owner transitions.
    settings.ScaleFactor=3;renderer->SetRenderSettings(settings);
    renderer->Start3DRendering();renderer->Stop();
    renderer->Start3DRendering();
    if(!Check(VulkanScanoutProbe::Raster(*renderer).GetPresentationRasterFrameStats().Rendered==2,"stop/restart skipped an enhanced child"))return false;
    renderer.reset();
    if(!Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A),"queued capture-input retirement changes guest data"))return false;
    std::puts("Queued capture inputs: scale change, stop/restart and owner destruction passed without CPU image readbacks");
    return true;
}

bool TestEnhancedTextureRaster(Vulkan::Context& context)
{
    auto nds = std::make_unique<NDS>(); nds->Reset(); auto& gpu = nds->GPU;
    auto renderer = std::make_unique<VulkanRenderer3D>(gpu.GPU3D, context);
    if (!renderer->Init()) return false;
    Vertex vertices[3] {}; melonDS::Polygon triangle {};
    TestScenes::SetTriangle(gpu.GPU3D, triangle, vertices);
    for (auto& vertex : vertices) for (auto& color : vertex.FinalColor) color = 511;
    vertices[1].TexCoords[1] = 8 * 16;
    vertices[2].TexCoords[0] = 8 * 16;
    gpu.GPU3D.RenderDispCnt = 1;
    gpu.MapVRAM_AB(0, 0x83); gpu.MapVRAM_AB(1, 0x8B); gpu.MapVRAM_E(4, 0x83);
    for (u32 p = 0; p < 128 * 1024; ++p) gpu.VRAM_A[p] = u8(p * 37 + (p >> 5));
    for (u32 p = 0; p < 128; p += 2) WriteBank(gpu, 1, p, 0x8000);
    for (u32 p = 0; p < 512; p += 2) WriteBank(gpu, 4, p, u16(p * 719));
    gpu.VRAMDirty[0].SetRange(0, 256);
    const std::vector<u8> guest(gpu.VRAM_A, gpu.VRAM_A + 128 * 1024);
    // Prime a second renderer with an unrelated key. Its native and scaled
    // misses now coincide, while the original warms native textures first.
    auto simultaneous = std::make_unique<VulkanRenderer3D>(gpu.GPU3D, context);
    if (!simultaneous->Init()) return false;
    simultaneous->SetRenderSettings(2, false, true);
    triangle.TexParam = (7u << 26) | 128;
    simultaneous->RenderFrame();
    if (!simultaneous->ReadNativeRaster()) return false;
    u32 enhancedCases = 0;
    for (u32 scale : {2u, 3u, 4u}) for (u32 format = 1; format <= 7; ++format)
    {
        triangle.TexParam = (format << 26) | (1u << 29);
        renderer->SetRenderSettings(scale);
        renderer->RenderFrame();
        const auto* native = renderer->ReadNativeRaster();
        if (!native) return false;
        const std::vector<u32> expectedNative(native, native + 256 * 192);
        int width, height; std::vector<u32> nearest, filtered;
        if (!renderer->ReadRasterRGBA(width, height, nearest)) return false;
        renderer->SetRenderSettings(scale, false, true);
        renderer->RenderFrame(); native = renderer->ReadNativeRaster();
        if (!Check(native && std::equal(expectedNative.begin(), expectedNative.end(), native),
            "texture scaling changes native raster pixels") ||
            !renderer->ReadRasterRGBA(width, height, filtered) ||
            !Check(width == int(256 * scale) && height == int(192 * scale), "scaled texture raster dimensions")) return false;
        enhancedCases += filtered != nearest;
        if (scale == 2)
        {
            const auto prior = simultaneous->GetTextureCacheStats().SharedScaledDecodes;
            simultaneous->RenderFrame();
            std::vector<u32> sharedNative, sharedScaled;
            if (!Read(*simultaneous, sharedNative, sharedScaled) ||
                !Check(simultaneous->GetTextureCacheStats().SharedScaledDecodes == prior + 1,
                       "simultaneous native and scaled misses must share one source decode") ||
                !Check(sharedNative == expectedNative && sharedScaled == filtered,
                       "shared source changes native or enhanced raster pixels")) return false;
        }
        const auto uploads = renderer->GetTextureCacheStats().Uploads;
        renderer->RenderFrame();
        std::vector<u32> repeated;
        if (!renderer->ReadRasterRGBA(width, height, repeated) ||
            !Check(repeated == filtered && renderer->GetTextureCacheStats().Uploads == uploads,
                "stable enhanced textures should retain their GPU cache entries") ||
            !Check(std::equal(guest.begin(), guest.end(), gpu.VRAM_A), "texture enhancement modifies guest source memory")) return false;
    }
    std::printf("Texture enhancement: 21 native parity pairs, %u nontrivial enhanced outputs\n", enhancedCases);
    return Check(enhancedCases > 0, "texture scaling never changes enhanced output");
}

bool TestCompressedPaletteModes(Vulkan::Context& context)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    auto renderer=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context);
    if(!renderer->Init())return false;
    renderer->SetRenderSettings(2);
    Vertex vertices[3]{};melonDS::Polygon polygon{};TestScenes::SetTriangle(gpu.GPU3D,polygon,vertices);
    for(auto& vertex:vertices)for(auto& color:vertex.FinalColor)color=511;
    gpu.GPU3D.RenderDispCnt=1;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_AB(1,0x8B);gpu.MapVRAM_E(4,0x83);
    polygon.TexParam=(5u<<26)|0x400;polygon.TexPalette=0x1F;
    // Every texel selects color 2. Modes 0/2 read it; modes 1/3 derive it from
    // colors 0/1. Place the former in a different 512-byte dependency block.
    for(u32 address=0x2000;address<0x2010;address+=2)WriteBank(gpu,0,address,0xAAAA);
    std::vector<u32> native,scaled,beforeNative,beforeScaled;
    const auto frame=[&]{renderer->RenderFrame();return Read(*renderer,native,scaled);};
    for(u32 mode=0;mode<4;++mode)
    {
        for(u32 address=0x1000;address<0x1008;address+=2)WriteBank(gpu,1,address,u16((mode<<14)|3));
        WriteBank(gpu,4,0x1FC,0x001F);WriteBank(gpu,4,0x1FE,0x03E0);WriteBank(gpu,4,0x200,0x7C00);
        if(!frame())return false;
        const auto uploads=renderer->GetTextureCacheStats().Uploads;
        beforeNative=native;beforeScaled=scaled;
        WriteBank(gpu,4,0x200,0x001F);
        const bool readsThird=mode==0||mode==2;
        if(!frame()||!Check(renderer->GetTextureCacheStats().Uploads==uploads+u32(readsThird),
            "compressed mode tracks only palette blocks affecting its decoded colors")||
           !Check((native!=beforeNative)==readsThird&&(scaled!=beforeScaled)==readsThird,
            "compressed palette-mode dependency does not match native/enhanced raster behavior"))return false;
        beforeNative=native;beforeScaled=scaled;
        const auto currentUploads=renderer->GetTextureCacheStats().Uploads;
        WriteBank(gpu,4,0x1FC,0x7C00);
        if(!frame()||!Check(renderer->GetTextureCacheStats().Uploads==currentUploads+1,
            "all compressed modes retain the base color dependency")||
           (!readsThird&&!Check(native!=beforeNative&&scaled!=beforeScaled,
            "interpolated compressed colors fail to observe their input colors")))return false;
    }
    std::puts("Texture cache: all four compressed palette modes, derived colors and cross-block dependencies passed");
    return true;
}
bool TestModelTransitions(Vulkan::Context& context)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    auto renderer=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context);if(!renderer->Init())return false;
    Vertex vertices[3]{};melonDS::Polygon polygon{};TestScenes::SetTriangle(gpu.GPU3D,polygon,vertices);
    for(auto& vertex:vertices)for(auto& color:vertex.FinalColor)color=511;
    vertices[1].TexCoords[1]=vertices[2].TexCoords[0]=8*16;gpu.GPU3D.RenderDispCnt=1;
    gpu.MapVRAM_AB(0,0x83);polygon.TexParam=7u<<26;
    for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x)WriteBank(gpu,0,(y*8+x)*2,u16(0x8000|((x*3+y)&31)|(((y*5+x)&31)<<5)|(((x*7+y*3)&31)<<10)));
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+128*1024);
    std::vector<u32> originalNative,native,scaled;std::array<std::vector<u32>,6> products;
    u64 expectedUploads=0;u32 distinct=0;
    for(auto model:{RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::GLScaleAlgorithm::CuNNy4x32,
        RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN,
        RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ,
        RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::GLScaleAlgorithm::NNEDI3}){
        renderer->SetRenderSettings(2,false,true,model);renderer->RenderFrame();if(!Read(*renderer,native,scaled))return false;
        if(originalNative.empty())originalNative=native;
        if(!Check(native==originalNative,"RGB model transition changes native raster")||
            !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A),"RGB model transition changes guest source bytes"))return false;
        const u32 id=u32(model);
        if(products[id].empty()){
            expectedUploads+=expectedUploads?1:2;products[id]=scaled;
            distinct+=model!=RendererSettings::GLScaleAlgorithm::Spline36&&scaled!=products[0];
        }else if(!Check(products[id]==scaled,"return to cached model changes its output"))return false;
        if(!Check(renderer->GetTextureCacheStats().Uploads==expectedUploads,"RGB models collide or duplicate the native texture entry"))return false;
        renderer->RenderFrame();std::vector<u32> repeatNative,repeat;
        if(!Read(*renderer,repeatNative,repeat)||!Check(repeat==scaled&&repeatNative==native&&renderer->GetTextureCacheStats().Uploads==expectedUploads,"warm model rebuilds its source or changes pixels"))return false;
    }
    return Check(distinct>0,"nonuniform model fixture must exercise reconstruction differences");
}

bool TestAlphaTransitions(Vulkan::Context& context,RendererSettings::TextureAlpha reconstructed=RendererSettings::TextureAlpha::Spline36)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    auto renderer=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context);if(!renderer->Init())return false;
    Vertex vertices[3]{};melonDS::Polygon polygon{};TestScenes::SetTriangle(gpu.GPU3D,polygon,vertices);
    for(auto& vertex:vertices)for(auto& color:vertex.FinalColor)color=511;
    vertices[1].TexCoords[1]=vertices[2].TexCoords[0]=8*16;gpu.GPU3D.RenderDispCnt=1;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_E(4,0x83);polygon.TexParam=1u<<26;
    for(u32 y=0;y<8;++y)for(u32 x=0;x<8;++x)gpu.VRAM_A[y*8+x]=u8(((x+y*3)%8)<<5|((x+y*5)&31));
    gpu.VRAMDirty[0].SetRange(0,256);
    for(u32 i=0;i<32;++i)WriteBank(gpu,4,i*2,u16((i&31)|(((i*7)&31)<<5)|(((i*11)&31)<<10)));
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+128*1024),palette(gpu.VRAM_E,gpu.VRAM_E+64*1024);
    std::vector<u32> originalNative,native,scaled;
    std::array<std::array<std::vector<u32>,4>,6> products;
    u64 expectedUploads=1;u32 changed=0;
    for(auto model:{RendererSettings::GLScaleAlgorithm::Spline36,RendererSettings::GLScaleAlgorithm::CuNNy4x32,
        RendererSettings::GLScaleAlgorithm::ArtCNN,RendererSettings::GLScaleAlgorithm::ArtCNNDN,
        RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ,
        RendererSettings::GLScaleAlgorithm::Spline36})
    for(auto alpha:{RendererSettings::TextureAlpha::Bilinear,reconstructed,
                    RendererSettings::TextureAlpha::Bilinear,reconstructed})
    {
        renderer->SetRenderSettings(2,false,true,model,alpha);renderer->RenderFrame();if(!Read(*renderer,native,scaled))return false;
        if(originalNative.empty())originalNative=native;
        if(!Check(native==originalNative,"alpha transition changes native raster")||
            !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A)&&std::equal(palette.begin(),palette.end(),gpu.VRAM_E),
                   "alpha transition changes guest texture/palette bytes"))return false;
        auto& product=products[u32(model)][u32(alpha)];
        if(product.empty()){
            product=scaled;++expectedUploads;
            if(alpha==reconstructed)changed+=product!=products[u32(model)][0];
        }else if(!Check(product==scaled,"return to alpha model changes retained GPU output"))return false;
        if(!Check(renderer->GetTextureCacheStats().Uploads==expectedUploads,"alpha cache keys collide or duplicate native storage"))return false;
        renderer->RenderFrame();std::vector<u32> repeatNative,repeat;
        if(!Read(*renderer,repeatNative,repeat)||!Check(repeatNative==native&&repeat==scaled&&
            renderer->GetTextureCacheStats().Uploads==expectedUploads,"warm alpha product rebuilds or changes"))return false;
    }
    std::printf("Texture alpha: 28 switch/return pairs, %u changed material-alpha products; native/guest/palette exact\n",changed);
    return Check(changed==6,"every RGB model must exercise independent material-alpha reconstruction");
}

bool TestModelNativeRaster(Vulkan::Context& context)
{
    auto nds=std::make_unique<NDS>();nds->Reset();auto& gpu=nds->GPU;
    auto renderer=std::make_unique<VulkanRenderer3D>(gpu.GPU3D,context);if(!renderer->Init())return false;
    Vertex vertices[3]{};melonDS::Polygon triangle{};TestScenes::SetTriangle(gpu.GPU3D,triangle,vertices);
    for(auto& vertex:vertices)for(auto& color:vertex.FinalColor)color=511;
    vertices[1].TexCoords[1]=vertices[2].TexCoords[0]=8*16;gpu.GPU3D.RenderDispCnt=1;
    gpu.MapVRAM_AB(0,0x83);gpu.MapVRAM_AB(1,0x8B);gpu.MapVRAM_E(4,0x83);
    for(u32 p=0;p<128*1024;++p)gpu.VRAM_A[p]=u8(p*37+(p>>5));gpu.VRAMDirty[0].SetRange(0,256);
    for(u32 p=0;p<128;p+=2)WriteBank(gpu,1,p,0x8000);
    for(u32 p=0;p<512;p+=2)WriteBank(gpu,4,p,u16(p*719));
    const std::vector<u8> guest(gpu.VRAM_A,gpu.VRAM_A+128*1024);u32 pairs=0,changed=0;
    for(auto model:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::ArtCNN,
            RendererSettings::GLScaleAlgorithm::ArtCNNDN,RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ})

    for(u32 scale:{2u,3u,4u})for(u32 format=1;format<=7;++format){
        triangle.TexParam=(format<<26)|(1u<<29);renderer->SetRenderSettings(scale);renderer->RenderFrame();
        const auto* baseline=renderer->ReadNativeRaster();if(!baseline)return false;
        const std::vector<u32> native(baseline,baseline+256*192);int width,height;std::vector<u32> nearest;
        if(!renderer->ReadRasterRGBA(width,height,nearest))return false;
            renderer->SetRenderSettings(scale,false,true,model);renderer->RenderFrame();const auto* actual=renderer->ReadNativeRaster();
            std::vector<u32> filtered;if(!Check(actual&&std::equal(native.begin(),native.end(),actual),"neural/xBRZ texture model changes native raster")||
                !renderer->ReadRasterRGBA(width,height,filtered)||!Check(width==int(256*scale)&&height==int(192*scale),"model raster extent")||
                !Check(std::equal(guest.begin(),guest.end(),gpu.VRAM_A),"model changes guest texture bytes"))return false;
            changed+=filtered!=nearest;++pairs;
    }
    std::printf("Texture RGB model integration: %u native/guest parity pairs, %u changed enhanced products\n",pairs,changed);
    return Check(pairs==105&&changed>0,"texture model fixtures must exercise all formats/scales and changed enhancement");
}

}

int RunVulkanTextureCacheTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestNativeFrameReuse(context)&&TestFilteredRasterReuse(context)&&
        TestDependencies(context)&&TestDependencies(context,true)&&TestImageRanges()&&TestImagePressure(context)&&TestUploadBatch(context)&&TestBudget(context)&&
        TestCompressedPaletteModes(context)&&TestEnhancedTextureRaster(context)?0:1;
}

int RunVulkanCaptureInputLifetimeTests()
{
    Vulkan::Context context;if(!context.Init())return 77;
    return TestQueuedCaptureInputRetirement()?0:1;
}

int RunVulkanTextureModelCacheTests(){
    Vulkan::Context context;if(!context.Init())return 77;
    if(!TestModelTransitions(context)||!TestModelNativeRaster(context))return 1;
    for(auto model:{RendererSettings::GLScaleAlgorithm::CuNNy4x32,RendererSettings::GLScaleAlgorithm::ArtCNN,
        RendererSettings::GLScaleAlgorithm::ArtCNNDN,RendererSettings::GLScaleAlgorithm::NNEDI3,RendererSettings::GLScaleAlgorithm::XBRZ})
        if(!TestDependencies(context,true,model))return 1;
    return 0;
}

int RunVulkanTextureAlphaCacheTests(){Vulkan::Context context;if(!context.Init())return 77;return TestAlphaTransitions(context)?0:1;}

int RunVulkanTextureXbrzAlphaCacheTests(){Vulkan::Context context;if(!context.Init())return 77;return TestAlphaTransitions(context,RendererSettings::TextureAlpha::XBRZ)?0:1;}

int RunVulkanTextureNeuralAlphaCacheTests(){Vulkan::Context context;if(!context.Init())return 77;return TestAlphaTransitions(context,RendererSettings::TextureAlpha::NNEDI3)?0:1;}
