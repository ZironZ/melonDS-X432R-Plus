// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanMoviePresentation.h"
#include "VulkanShaderPrograms.h"
#include "BitmapRowSampling.h"
#include "Platform.h"
#include "NDS.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace melonDS
{
namespace
{
constexpr u32 Pixels = 2*256*192;
}

void VulkanMoviePresentation::Reset()
{
    Detector.Reset();
    Active={}; Ready={}; CompletedBanks=0; Bitmaps={};
    for (auto& proof:Scanout) proof.Started=proof.Eligible=false;
    for (auto& s:Surfaces) s.Source=-1;
}

void VulkanMoviePresentation::BeginFrame(GPU& gpu)
{
    Frame = gpu.NDS.NumFrames;
    Active={};
    for (auto& proof:Scanout) proof.Started=proof.Eligible=false;
    Detector.BeginFrame(gpu);
    // Start each refresh with a completed source. ResolveScanout can advance
    // it if all visible texels prove a subsequently retired picture.
    CompletedBanks=0;
    for (unsigned bank=0;bank<4;++bank) {
        u32 base;
        if (Detector.Converted(gpu,bank,base).pixels) CompletedBanks |= 1u<<bank;
    }
    for (unsigned i=0;i<2;++i) Bitmaps[i]=Detector.Bitmap(gpu,i,BitmapBanks[i]);
}

bool VulkanMoviePresentation::Select(u32 engine, MoviePicture p, int source, const char* route)
{
    if (!p.pixels || p.width != 256 || !p.height || p.height>256 || Failed) return false;
    auto& s=Surfaces[engine];
    const bool same=s.Source==source && s.Generation==p.generation && s.Width==p.width && s.Height==p.height;
    if (Active[engine]) return same;
    if (!GPUMask && !HasPixels()) Mask.assign(Pixels,0);
    if (!same) StorePicture(s,p,source);
    s.Route=route;
    Active[engine]=true;
    return true;
}

u32 VulkanMoviePresentation::LatchDirectDisplay(GPU& gpu, u32 bank, u32 screen, u32 line, u16 brightness)
{
    auto picture = Detector.Display(gpu, bank);
    int source = 0;
    if (!picture.pixels && (CompletedBanks & gpu.VRAMMap_LCDC & (1u << bank)))
    {
        u32 base;
        const auto candidate = Detector.Converted(gpu, bank, base);
        if (candidate.pixels && !base && candidate.height == 192)
        {
            picture = Detector.Present(gpu, 0, bank);
            source = 2;
        }
    }
    if (!Select(0, picture, source, "display")) return 0;
    const u32 control = (u32(brightness) << 16) | (line+1);
    if (!GPUMask) std::fill_n(Row(screen, line), 256, control);
    return control;
}

VulkanMoviePresentation::LayerSource VulkanMoviePresentation::LatchLayer(GPU& gpu, u32 i)
{
    const auto& engine=i ? gpu.GPU2D_B : gpu.GPU2D_A;
    const u32 display=engine.DispCnt;
    const u32 control=(u32(i ? gpu.MasterBrightnessB : gpu.MasterBrightnessA)<<16) | (i<<9);
    if ((!CompletedBanks && !Bitmaps[i].pixels) || !engine.Enabled || engine.ForcedBlank ||
        ((display>>16)&(i ? 1u : 3u))!=1u || (!i && (display&0x108)==0x108 && gpu.GPU3D.RenderNumPolygons))
        return {};
    const u32 mode=display&7;
    for (u32 bg=2;bg<=3;++bg)
    {
        const u32 cnt=engine.BGCnt[bg], rot=bg-2;
        const bool extended=bg==2 ? mode==5 : mode>=3 && mode<=5;
        if (!extended || (cnt&0xc4)!=0x84 || !(engine.LayerEnable&(1u<<bg)) ||
            engine.BGXRefInternal[rot] || engine.BGRotA[rot]!=256 || engine.BGRotB[rot] ||
            engine.BGRotC[rot] || engine.BGRotD[rot]!=256) continue;
        const auto layout=ExtendedBitmapLayout::Decode(cnt);
        const s32 y=engine.BGYRefInternal[rot];
        if (layout.Width!=256 || y<0 || (y&255) || u32(y>>8)>=layout.Height) continue;
        const u32 address=layout.MapOffset+(y>>8)*512;
        const u32 mapping=i ? gpu.VRAMMap_BBG[(address>>14)&7] : gpu.VRAMMap_ABG[(address>>14)&31];
        if (!mapping || mapping>8u || (mapping&(mapping-1))) continue;
        const u32 bank=__builtin_ctz(mapping);
        u32 base=0;
        auto picture=(CompletedBanks&mapping) ? Detector.Converted(gpu,bank,base) : MoviePicture{};
        const u64 generation=picture.generation;
        int source=2;
        if (picture.pixels) picture=Detector.Present(gpu,i,bank);
        else
        {
            if (!Bitmaps[i].pixels || BitmapBanks[i]!=bank) continue;
            // Reconfirm a previously qualified bitmap after any mid-frame remap.
            u32 bitmapBank;
            picture=Detector.Bitmap(gpu,i,bitmapBank);
            if (!picture.pixels || bitmapBank!=bank) continue;
            source=1;
        }
        const u32 offset=(address&0x1ffff)-base;
        if (!picture.pixels || offset>=picture.height*512 || (offset&511) ||
            !Select(i,picture,source,i ? "bg-b" : "bg-a")) continue;
        return {1u<<bg,bank,base,picture.height,control|(offset/512+1),source==2 && picture.height==192,generation};
    }
    if ((display&0x1060)!=0x1020) return {};
    const auto* pages=i ? gpu.VRAMMap_BOBJ : gpu.VRAMMap_AOBJ;
    for (u32 bank=0;bank<4;++bank)
    {
        if (!(CompletedBanks&(1u<<bank))) continue;
        u32 base;
        const auto converted=Detector.Converted(gpu,bank,base);
        if (!converted.pixels || std::find(pages,pages+(i ? 8 : 16),1u<<bank)==pages+(i ? 8 : 16)) continue;
        const auto picture=Detector.Present(gpu,i,bank);
        if (Select(i,picture,2,i ? "obj-b" : "obj-a"))
            return {16,bank,base,picture.height,control,picture.height==192,converted.generation};
        break;
    }
    return {};
}

void VulkanMoviePresentation::StorePicture(Picture& s, MoviePicture p, int source)
{
    // Converted and direct scanout can qualify the same pixels through
    // different generation counters during the first bank handoff.
    bool changed=s.Source<0 || s.Width!=p.width || s.Height!=p.height;
    s.RGBA.resize(p.width*p.height);
    for (size_t i=0;i<s.RGBA.size();++i) {
        const u32 c=p.pixels[i];
        const u32 rgba=p.rgba888 ? p.rgba888[i] : 0xff000000u|((c&31)<<3)|((c&0x3e0)<<6)|((c&0x7c00)<<9);
        changed |= s.RGBA[i]!=rgba;
        s.RGBA[i]=rgba;
    }
    s.Dirty |= changed;
    s.Width=p.width; s.Height=p.height; s.Source=source; s.Generation=p.generation;
}

u16* VulkanMoviePresentation::ObserveScanout(u32 engine,u32 screen,u32 line,u32 bank,u32 base,u64 generation)
{
    auto& proof=Scanout[engine];
    if (!proof.Started) {
        proof.Started=true; proof.Eligible=line==0; proof.Screen=screen; proof.Bank=bank;
        proof.Base=base; proof.Generation=generation; proof.Rows=0;
        if (proof.Eligible) proof.Pixels.resize(256*192);
    }
    proof.Eligible &= line==proof.Rows && proof.Screen==screen && proof.Bank==bank && proof.Base==base;
    ++proof.Rows;
    return proof.Eligible ? proof.Pixels.data()+line*256 : nullptr;
}

void VulkanMoviePresentation::ResolveScanout(GPU& gpu)
{
    // A guest copy can retire after scanout starts even though all displayed
    // texels already belong to the new picture. Advance only with exact
    // whole-screen RGB555 agreement, including layer ownership on every row.
    for (unsigned i=0;i<2;++i) {
        const auto& proof=Scanout[i];
        if (!Active[i] || !proof.Eligible || proof.Rows!=192 || Surfaces[i].Source!=2) continue;
        u32 base;
        const auto p=Detector.Converted(gpu,proof.Bank,base);
        if (!p.pixels || p.width!=256 || p.height!=192 || base!=proof.Base || p.generation==proof.Generation) continue;
        bool matches=true;
        for (unsigned y=0;y<192 && matches;++y) {
            const auto* mask=Row(proof.Screen,y);
            for (unsigned x=0;x<256;++x) {
                const unsigned n=y*256+x;
                if ((mask[x]&1023)!=((i<<9)|(y+1)) || proof.Pixels[n]!=(p.pixels[n]&0x7fff)) {
                    matches=false;
                    break;
                }
            }
        }
        if (matches) {
            const auto next=Detector.Present(gpu,i,proof.Bank,true);
            StorePicture(Surfaces[i],next,2);
        }
    }
}

bool VulkanMoviePresentation::Wait()
{
    if (Pending && vkWaitForFences(Context.GetDevice(),1,&Fence,VK_TRUE,UINT64_MAX)!=VK_SUCCESS) return false;
    Pending=false;
    return true;
}

VulkanMoviePresentation::~VulkanMoviePresentation()
{
    Wait();
    const auto device=Context.GetDevice();
    if (Command) vkFreeCommandBuffers(device,Context.GetCommandPool(),1,&Command);
    if (Fence) vkDestroyFence(device,Fence,nullptr);
    if (Pipeline) vkDestroyPipeline(device,Pipeline,nullptr);
    if (Layout) vkDestroyPipelineLayout(device,Layout,nullptr);
    if (Pool) vkDestroyDescriptorPool(device,Pool,nullptr);
    if (SetLayout) vkDestroyDescriptorSetLayout(device,SetLayout,nullptr);
    for (auto& image:Images) Vulkan::DestroyBuffer(device,image);
    Vulkan::DestroyBuffer(device,MaskUpload); Vulkan::DestroyBuffer(device,Download);
}

bool VulkanMoviePresentation::Init()
{
    const auto device=Context.GetDevice();
    const VkDeviceSize size=VkDeviceSize(Pixels)*Scale*Scale*4;
    if (!GPUMask && !Vulkan::CreateHostBuffer(Context,MaskUpload,Pixels*4,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) return false;
    for (auto& image:Images)
        if (!Vulkan::CreateDeviceBuffer(Context,image,size,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return false;
    VkDescriptorSetLayoutBinding bindings[5]{};
    for (u32 i=0;i<5;++i) bindings[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,5,bindings};
    if (vkCreateDescriptorSetLayout(device,&si,nullptr,&SetLayout)!=VK_SUCCESS) return false;
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,5};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,1,1,&ps};
    if (vkCreateDescriptorPool(device,&pi,nullptr,&Pool)!=VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,Pool,1,&SetLayout};
    if (vkAllocateDescriptorSets(device,&ai,&Set)!=VK_SUCCESS) return false;
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT,0,16};
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&SetLayout,1,&range};
    if (vkCreatePipelineLayout(device,&li,nullptr,&Layout)!=VK_SUCCESS) return false;
    Pipeline=Vulkan::CreateComputePipeline(Context,Layout,VulkanShaders::CutsceneComposite(),"CutsceneComposite");
    VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,Context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    if (!Pipeline || vkAllocateCommandBuffers(device,&ci,&Command)!=VK_SUCCESS) return false;
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return vkCreateFence(device,&fi,nullptr,&Fence)==VK_SUCCESS;
}

bool VulkanMoviePresentation::Render(u32 slot, VkDescriptorBufferInfo base, u32 frame)
{
    return !GPUMask && base.buffer && RenderInto(slot, base, frame, {}, 3u);
}

bool VulkanMoviePresentation::Render(u32 slot, VkDescriptorBufferInfo base, u32 frame, VkDescriptorBufferInfo gpuMask)
{
    return GPUMask && base.buffer && gpuMask.buffer && gpuMask.range==Pixels*sizeof(u32) && RenderInto(slot,base,frame,{},3u,gpuMask);
}

u32 VulkanMoviePresentation::RenderOpaqueLCDs(VkDescriptorBufferInfo destination)
{
    if (GPUMask || !HasPixels() || !destination.buffer || destination.range != VkDeviceSize(Pixels)*Scale*Scale*4)
        return 0;
    // A verified scanout can still advance the source at the late compositor.
    for (const auto& proof : Scanout)
        if (proof.Started && proof.Eligible) return 0;
    u32 screens = 0;
    for (u32 screen = 0; screen < 2; ++screen) {
        const auto first = Mask.begin() + screen * (Pixels / 2);
        const auto end = first + Pixels / 2;
        const bool covered = *first != 0;
        if (!std::all_of(first, end, [covered](u32 pixel) { return (pixel != 0) == covered; }))
            return 0;
        if (covered) screens |= 1u << screen;
    }
    return screens && RenderInto(0, {}, Frame, destination, screens) ? screens : 0;
}

bool VulkanMoviePresentation::RenderInto(u32 slot, VkDescriptorBufferInfo base, u32 frame,
                                         VkDescriptorBufferInfo destination, u32 screens, VkDescriptorBufferInfo gpuMask)
{
    std::array<bool,2> used{};
    if (gpuMask.buffer) used=Active;
    else for (u32 m:Mask) if (m) used[(m>>9)&1]=true;
    if ((!used[0]&&!used[1]) || Failed || !Wait()) return false;
    if (!Fence && !Init()) {
        Failed=true;
        Platform::Log(Platform::LogLevel::Warn,"Vulkan: cutscene compositor unavailable\n");
        return false;
    }
    const auto device=Context.GetDevice();
    if (!gpuMask.buffer) std::memcpy(MaskUpload.Mapped,Mask.data(),Pixels*4);
    const auto mask=gpuMask.buffer ? gpuMask : VkDescriptorBufferInfo{MaskUpload.Handle,0,MaskUpload.Size};
    // On the opaque path every dispatched texel selects a movie source.
    // Bind a valid unused descriptor without aliasing the destination.
    if (!base.buffer) base = mask;
    VkDescriptorBufferInfo buffers[]{base,mask,base,base,destination.buffer ? destination : Output(slot)};
    u32 params[]{Scale,0,0,u32(screens == 2u)};
    const auto algorithm=RendererSettings::CutsceneAlgorithm(Mode);
    for (unsigned i=0;i<2;++i) if (used[i]) {
        auto& s=Surfaces[i];
        if (!s.Scaler) s.Scaler=std::make_unique<VulkanTextureScaler>(Context);
        if (s.Dirty && !s.Scaler->Prepare(s.Width,s.Height,Scale,s.RGBA.data(),false,algorithm,RendererSettings::TextureAlpha::Bilinear,TextureScalerOutput::RGBA8))
            return false;
        auto& output=s.Scaler->GetOutput();
        buffers[i+2]={output.Handle,0,output.Size};
        params[i+1]=s.Scaler->GetRGBAOffset();
    }
    VkWriteDescriptorSet writes[5]{};
    for (u32 i=0;i<5;++i) writes[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,Set,i,0,1,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,nullptr,&buffers[i],nullptr};
    vkUpdateDescriptorSets(device,5,writes,0,nullptr);
    vkResetCommandBuffer(Command,0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    if (vkBeginCommandBuffer(Command,&begin)!=VK_SUCCESS) return false;
    for (unsigned i=0;i<2;++i) if (used[i] && Surfaces[i].Dirty) Surfaces[i].Scaler->Record(Command);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,
        VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_MEMORY_READ_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT};
    vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    vkCmdBindPipeline(Command,VK_PIPELINE_BIND_POINT_COMPUTE,Pipeline);
    vkCmdBindDescriptorSets(Command,VK_PIPELINE_BIND_POINT_COMPUTE,Layout,0,1,&Set,0,nullptr);
    vkCmdPushConstants(Command,Layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(params),params);
    vkCmdDispatch(Command,32*Scale,24*Scale,screens == 3u ? 2 : 1);
    barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT; barrier.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(Command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&barrier,0,nullptr,0,nullptr);
    if (vkEndCommandBuffer(Command)!=VK_SUCCESS || vkResetFences(device,1,&Fence)!=VK_SUCCESS) return false;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount=1; submit.pCommandBuffers=&Command;
    Pending=vkQueueSubmit(Context.GetQueue(),1,&submit,Fence)==VK_SUCCESS;
    if (Pending) for (unsigned i=0;i<2;++i) if (used[i]) {
        auto& s=Surfaces[i];
        static const bool trace=std::getenv("MELONDS_MOVIE_TRACE")!=nullptr;
        if (trace) std::fprintf(stderr,"movie-scale %s %u %ux%u %llu %s\n",s.Route,frame,s.Width,s.Height,
            (unsigned long long)s.Generation,s.Dirty?"build":"reuse");
        s.Dirty=false;
    }
    return Pending;
}

bool VulkanMoviePresentation::Readback(u32 slot, void** top, void** bottom)
{
    if (!Wait()) return false;
    if (!Download.Handle && !Vulkan::CreateHostBuffer(Context,Download,Images[slot].Size,VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) return false;
    if (!Vulkan::ReadbackBuffer(Context,Images[slot],Download)) return false;
    *top=Download.Mapped;
    *bottom=static_cast<u32*>(Download.Mapped)+256*192*Scale*Scale;
    return true;
}
}
