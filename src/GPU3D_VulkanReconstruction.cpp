// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "GPU3D_Vulkan.h"
#include "GPU3D_TexcacheMip.h"
#include "GPU3D_TextureMipPolicy.h"
#include "VulkanTextureScaler.h"
#include "GPU.h"
#include "Platform.h"
#include <algorithm>

namespace melonDS
{
VulkanRenderer3D::TextureResource* VulkanRenderer3D::GetReconstructedTexture(
    const TextureReconstructionGroup& group,u32 scale,bool filtered)
{
    const u64 cost=u64(group.Width)*group.Height*scale*scale;
    const bool fractional=group.HasFractionalAlpha();
    if(scale<=1||SourceMipScaling||group.Domain.empty()||cost>TextureReconstructionRetentionLimits::Texels)return nullptr;
    const auto alpha=RequestedTextureAlpha;
    const u64 policy=TextureResourcePolicy(scale,filtered,RequestedTextureAlgorithm,alpha)|
        (QualityAlphaHandling?1ull<<47:0);
    ReconstructionWorkspace.Assemble(group,{GPU.VRAMFlat_Texture,GPU.VRAMFlat_TexPal},ReconstructionSource);
    const auto frame=CurrentTextureFrame();
    using Limits = TextureReconstructionRetentionLimits;
    size_t frameEntries = 0;
    u64 frameTexels = 0, retained = 0;
    ReconstructionResource* match = nullptr;
    for (const auto& entry : ReconstructionTextures)
    {
        retained += entry->Cost;
        if (entry->Texture.LastUsedFrame == frame)
        {
            ++frameEntries;
            frameTexels += entry->Cost;
        }
        if (entry->Policy == policy && entry->Matches(group, ReconstructionSource))
            match = entry.get();
    }
    if (!Limits::CanUseThisFrame(match && match->Texture.LastUsedFrame == frame, frameEntries, frameTexels, cost))
        return nullptr;
    if (match)
    {
        match->Texture.LastUsedFrame = frame;
        ++ReconstructionHits;
        return &match->Texture;
    }
    while (Limits::NeedsEviction(ReconstructionTextures.size(), retained, cost))
    {
        auto oldest=std::min_element(ReconstructionTextures.begin(),ReconstructionTextures.end(),
            [](const auto& a,const auto& b){return a->Texture.LastUsedFrame<b->Texture.LastUsedFrame;});
        if(oldest==ReconstructionTextures.end()||(*oldest)->Texture.LastUsedFrame>=frame)return nullptr;
        retained-=(*oldest)->Cost;DestroyTextureResource((*oldest)->Texture);ReconstructionTextures.erase(oldest);
    }
    auto entry=std::make_unique<ReconstructionResource>();
    entry->Width=group.Width;entry->Height=group.Height;entry->FractionalAlpha=fractional;
    entry->Policy=policy;entry->Cost=cost;entry->Source=ReconstructionSource;entry->Domain=group.Domain;
    ExtendTextureReconstructionDomain(group.Width,group.Height,ReconstructionSource,group.Domain);
    if(!fractional&&!UseLegacyTextureAlpha(scale))
        TextureMipPadTransparentRGB(group.Width,group.Height,ReconstructionSource.data(),QualityAlphaHandling);
    auto& texture=entry->Texture;texture.BinaryAlpha=!fractional;texture.LastUsedFrame=frame;
    const u32 width=group.Width*scale,height=group.Height*scale;
    if(filtered)texture.MipLevels=NativeMipFloor?
        TextureNativeMipmapLevelCount(width,height,scale,RendererSettings::GetTextureFilterMipMinDimension(TextureFilter.MipDepth)):
        TextureMipmapLevelCount(width,height,RendererSettings::GetTextureFilterMipMinDimension(TextureFilter.MipDepth));
    texture.Texels=TextureMipmapTexels(width,height,texture.MipLevels);
    TextureUploadSettings upload;upload.Scale=scale;upload.BinaryAlpha=!fractional;
    upload.Algorithm=RequestedTextureAlgorithm;upload.Alpha=alpha;
    // GL builds alpha-aware lower levels for assembled fractional artwork too;
    // the top level retains its original fractional alpha classification.
    upload.PreserveTransparentRGB=!UseLegacyTextureAlpha(scale);
    upload.AlphaMips=filtered&&TextureFilter.MipmapAlphaHandling;
    if(!CreateImage(width,height,filtered?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_R8G8B8A8_UINT,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT|(filtered?VK_IMAGE_USAGE_TRANSFER_SRC_BIT:0),
        texture.Image,texture.Memory,texture.View,VK_IMAGE_VIEW_TYPE_2D_ARRAY,1,texture.MipLevels)||
        !UploadTexture(texture,width,height,ReconstructionSource.data(),upload))
    {DestroyTextureResource(texture);return nullptr;}
    auto* result=&entry->Texture;ReconstructionTextures.push_back(std::move(entry));
    if(ReconstructionUploads++==0)Platform::Log(Platform::LogLevel::Info,"Vulkan: connected 3D texture reconstruction active\n");
    return result;
}

void VulkanRenderer3D::ResetTextureReconstruction()
{
    for(auto& entry:ReconstructionTextures)DestroyTextureResource(entry->Texture);
    ReconstructionTextures.clear();ReconstructionPlan.Reset();ReconstructionWorkspace.Reset();
    std::vector<u32>().swap(ReconstructionSource);ReconstructionUploads=ReconstructionHits=0;
}
}
