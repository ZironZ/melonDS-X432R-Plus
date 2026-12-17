// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later
#include "VulkanWindowCompositor.h"
#include "ScreenTemporalFilter.h"
#include "ScreenSharpen.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#ifdef OGLRENDERER_ENABLED
#include "ScreenGLReference.h"
#include <QDirIterator>
#include <QImage>
#include <QJsonDocument>
#include "ScreenReplayLayout.h"
#endif
using namespace melonDS;
namespace {
bool Cases(Vulkan::Context& context,int qualification)
{
    const auto device=context.GetDevice();
    Vulkan::Buffer sourceBuffer,readback;
    if(!Vulkan::CreateHostBuffer(context,sourceBuffer,256,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)||
        !Vulkan::CreateHostBuffer(context,readback,16*16*4,VK_BUFFER_USAGE_TRANSFER_DST_BIT))return false;
    VkCommandBuffer command;const VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,nullptr,
        context.GetCommandPool(),VK_COMMAND_BUFFER_LEVEL_PRIMARY,1};
    if(vkAllocateCommandBuffers(device,&alloc,&command)!=VK_SUCCESS)return false;
    u32 comparisons=0,active=0,different=0,maximum=0;bool ok=true;
    const bool combined=qualification!=0;
    for(u32 mode:{1u,2u})for(u32 layout=combined?4:0;layout<(combined?6u:4u)&&ok;++layout)
    for(int strength=combined?1:2;strength<=(combined?4:2)&&ok;++strength)
    {
        std::vector<std::vector<u32>> cpuControl;
        for(bool gpu:{false,true})
        {
            Vulkan::WindowCompositor compositor(context);if(!compositor.Init())return false;
            std::deque<std::vector<u32>> frames;u32 last=0,oldWidth=0;bool valid=false;
            const u32 sequence[]{0,1,2,3,4,4,5,10,11,12,13,14,15,16};
            for(u32 step=0;step<std::size(sequence)&&ok;++step)
            {
                const u32 frame=sequence[step],sw=step<10?4:2,sh=2,stride=sw+3;
                const bool rotated=layout==2||layout==3||layout==5;
                const u32 bw=sw*2,bh=sh*2,w=rotated?bh:bw,h=rotated?bw:bh;
                const bool linear=layout==1||combined;
                std::array<u32,64> padded{};std::vector<u32> pixels(sw*sh);
                for(u32 y=0;y<sh;++y)for(u32 x=0;x<sw;++x)
                {
                    u32 c=0xFF000000u|((x*60+y*20)&255)|(((x*28+y*36)&255)<<8)|(((x*12+y*80)&255)<<16);
                    if(frame&1)c^=0x00FFFFFFu;
                    pixels[y*sw+x]=padded[1+y*stride+x]=c;
                }
                if(valid&&frame==last&&sw==oldWidth){}
                else {
                    if(!valid||frame-last!=1||sw!=oldWidth)frames.clear();
                    frames.push_front(pixels);if(frames.size()>5)frames.pop_back();
                    last=frame;oldWidth=sw;valid=true;
                }
                const u32 ready=frames.size()>=ScreenEffects::TemporalHistorySlots(mode)?mode:0;
                std::memcpy(sourceBuffer.Mapped,padded.data(),sizeof(padded));
                Vulkan::WindowPixels source{{sourceBuffer.Handle,0,sourceBuffer.Size},gpu?nullptr:padded.data(),sw,sh,1,stride,mode,frame};
                Vulkan::WindowQuad quad{{0,0,float(w),0,0,float(h),float(w),float(h)},0,linear,true};
                if(layout==0||layout==3)quad.Sharpen=0.25f;
                if(combined)quad.Sharpen=ScreenEffects::SharpenAmount(strength);
                if(rotated)quad.Corners={float(w),0,float(w),float(h),0,0,0,float(h)};
                if(qualification==1&&!Vulkan::WindowCompositor::SupportsSharpen(source,quad)){ok=false;break;}
                if(!compositor.Resize(w,h)){ok=false;break;}
                // Preparation followed by skipped acquisition must not advance
                // or invalidate the committed history, even across a frame gap.
                if(step==4){auto skipped=source;skipped.FrameNumber=100;
                    if(!compositor.Prepare({skipped})){ok=false;break;}}
                if(!compositor.Prepare({source})){ok=false;break;}
                vkResetCommandBuffer(command,0);const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,nullptr,VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
                if(vkBeginCommandBuffer(command,&begin)!=VK_SUCCESS){ok=false;break;}
                compositor.Record(command,{quad});VkBufferImageCopy copy{};copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};copy.imageExtent={w,h,1};
                vkCmdCopyImageToBuffer(command,compositor.GetImage(),VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,readback.Handle,1,&copy);
                const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER,nullptr,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT};
                vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&host,0,nullptr,0,nullptr);
                const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO,nullptr,0,nullptr,nullptr,1,&command};
                if(vkEndCommandBuffer(command)!=VK_SUCCESS||vkQueueSubmit(context.GetQueue(),1,&submit,VK_NULL_HANDLE)!=VK_SUCCESS||
                    vkQueueWaitIdle(context.GetQueue())!=VK_SUCCESS){ok=false;break;}
                const auto* output=static_cast<const u32*>(readback.Mapped);
                const std::vector<u32> actual(output,output+w*h);
                if(!gpu)cpuControl.push_back(actual);
                else if(actual!=cpuControl[step]){std::fprintf(stderr,"Window history CPU/GPU source mismatch mode=%u layout=%u frame=%u\n",mode,layout,frame);ok=false;break;}
#ifdef OGLRENDERER_ENABLED
                std::array<std::vector<u32>,4> previous;
                for(u32 i=0;i<4;++i)previous[i]=ready&&i+1<frames.size()?frames[i+1]:pixels;
                std::vector<u32> gl,shared;
                if(!ScreenGLReference(pixels.data(),sw,sh,bw,bh,linear,quad.Sharpen,gl,true,ready,&previous)||
                    !ScreenGLReference(pixels.data(),sw,sh,bw,bh,linear,quad.Sharpen,shared,false,ready,&previous)||gl!=shared){ok=false;break;}
                for(u32 y=0;y<h&&ok;++y)for(u32 x=0;x<w;++x)
                {
                    const u32 expected=rotated?gl[(bh-1-x)*bw+y]:gl[y*w+x];
                    if(actual[y*w+x]!=expected){
                        if(combined){
                            ++different;u32 delta=0;
                            for(u32 c=0;c<3;++c)delta=std::max(delta,u32(std::abs(int((actual[y*w+x]>>(c*8))&255)-int((expected>>(c*8))&255))));
                            maximum=std::max(maximum,delta);
                            if(delta<=1&&(actual[y*w+x]>>24)==(expected>>24)){++comparisons;continue;}
                        }
                        std::fprintf(stderr,"Window history mode=%u layout=%u strength=%d GPU=%u step=%u xy=%u,%u VK=%08x originalGL=%08x\n",
                            mode,layout,strength,gpu,step,x,y,actual[y*w+x],expected);ok=false;break;
                    }
                    ++comparisons;
                }
#endif
                active+=ready!=0;
            }
        }
    }
    vkFreeCommandBuffers(device,context.GetCommandPool(),1,&command);
    Vulkan::DestroyBuffer(device,sourceBuffer);Vulkan::DestroyBuffer(device,readback);
    std::printf("Window temporal history: %u active frames, %u original-GL pixel comparisons, CPU/GPU cropped strides, duplicate/skipped frames, resize and rotation %s\n",
        active,comparisons,ok?"passed":"FAILED");
    if(combined)std::printf("Combined linear/temporal/sharpen %s: %u pixels, %u different, maxChannel8=%u, exact alpha\n",
        qualification==1?"one-level qualification":"strict diagnostic",comparisons,different,maximum);
    return ok&&active>0&&(qualification!=2||!different);
}
}
int RunVulkanWindowHistoryTests(int qualification)
{
#ifndef OGLRENDERER_ENABLED
    if(qualification)return 77;
#endif
#ifdef OGLRENDERER_ENABLED
    int argc=1;char name[]="window-history";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
#endif
    Vulkan::Context context;if(!context.Init())return 77;
    return Cases(context,qualification)?0:1;
}

// Optional local replay oracle. Historical source frames are exported by the
// deterministic replay, never regenerated from the presenter under test.
int RunVulkanWindowHistoryEncodingTests(int qualification)
{
#ifndef OGLRENDERER_ENABLED
    return 77;
#else
    int argc=1;char name[]="window-history-replay";char* argv[]{name,nullptr};QGuiApplication app(argc,argv);
    const auto root=qEnvironmentVariable("MELONDS_WINDOW_HISTORY_REPLAY");if(root.isEmpty())return 77;
    QDirIterator windows(root,{"window.png"},QDir::Files,QDirIterator::Subdirectories);
    const bool combined=qualification!=0;u32 count=0,maximum=0;u64 compared=0,different=0;
    while(windows.hasNext())
    {
        const auto path=windows.next(),directory=QFileInfo(path).path();
        if(combined&&!path.contains("/vulkan-native/"))continue;
        QImage actual(path);std::optional<ScreenReplayLayout> layout;QJsonObject settings;
        if(combined){
            QFile inputs(directory+"/../../../inputs.json");if(!inputs.open(QIODevice::ReadOnly))return 1;
            settings=QJsonDocument::fromJson(inputs.readAll()).object();
            layout=ScreenReplayLayout::Build(settings,actual.size());
            if(!layout||settings.value("profile").toString()!="native-linear-sharpen")return 1;
        }
        else if(actual.size()!=QSize(512,192))return 1;
        actual=actual.convertToFormat(QImage::Format_ARGB32);
        bool parsed=false;const u32 frame=QFileInfo(directory).fileName().mid(5).toUInt(&parsed);if(!parsed||frame<4)return 1;
        const u32 mode=combined?settings.value("screenGhosting").toInt():path.contains("/mode2/")?2:1;
        if(mode<1||mode>2)return 1;
        for(u32 screen=0;screen<2;++screen)
        {
            const QString file=screen?"/final-bottom.png":"/final-top.png";
            QImage current(directory+file);if(current.isNull())return 1;current=current.convertToFormat(QImage::Format_ARGB32);
            std::array<std::vector<u32>,4> previous;
            for(u32 i=0;i<4;++i)
            {
                const auto parent=QFileInfo(directory).path();
                QImage image(parent+QString("/frame%1").arg(frame-i-1,6,10,QChar('0'))+file);
                if(image.size()!=current.size())return 1;image=image.convertToFormat(QImage::Format_ARGB32);
                previous[i].resize(image.width()*image.height());
                for(int y=0;y<image.height();++y)std::memcpy(previous[i].data()+y*image.width(),image.constScanLine(y),image.width()*4);
            }
            std::vector<u32> expected;
            if(combined){
                if(!ScreenGLReference(reinterpret_cast<const u32*>(current.constBits()),current.width(),current.height(),
                    actual.width(),actual.height(),true,0.25f,expected,true,mode,&previous,&layout->Corners[screen]))return 1;
                const auto bounds=layout->Bounds[screen];
                for(int y=bounds.top();y<=bounds.bottom();++y)for(int x=bounds.left();x<=bounds.right();++x){
                    const u32 value=reinterpret_cast<const u32*>(actual.constScanLine(y))[x],wanted=expected[y*actual.width()+x];
                    if(value!=wanted){
                        ++different;u32 delta=0;for(u32 c=0;c<3;++c)
                            delta=std::max(delta,u32(std::abs(int((value>>(8*c))&255)-int((wanted>>(8*c))&255))));
                        maximum=std::max(maximum,delta);
                        if(delta>1||(value>>24)!=(wanted>>24)){
                            std::fprintf(stderr,"Combined replay mode=%u frame=%u xy=%d,%d VK=%08x GL=%08x\n",mode,frame,x,y,value,wanted);return 1;
                        }
                    }
                    ++compared;
                }
                continue;
            }
            if(!ScreenGLReference(reinterpret_cast<const u32*>(current.constBits()),current.width(),current.height(),256,192,false,0,expected,true,mode,&previous))return 1;
            for(u32 y=0;y<192;++y)for(u32 x=0;x<256;++x)
            {
                const u32 color=reinterpret_cast<const u32*>(actual.constScanLine(y))[screen*256+x];
                if(color!=expected[y*256+x]){
                    std::vector<u32> currentOnly;
                    if(!ScreenGLReference(reinterpret_cast<const u32*>(current.constBits()),current.width(),current.height(),256,192,false,0,currentOnly,true,0))return 1;
                    const u32 sx=(2*x+1)*u32(current.width())/512,sy=(2*y+1)*u32(current.height())/384;
                    const u32 point=reinterpret_cast<const u32*>(current.constScanLine(sy))[sx];
                    std::fprintf(stderr,"Replay temporal mode=%u frame=%u screen=%u xy=%u,%u VK=%08x originalGL=%08x; originalGL current-only=%08x Vulkan-centre source=%08x\n",
                        mode,frame,screen,x,y,color,expected[y*256+x],currentOnly[y*256+x],point);return 1;}
                ++compared;
            }
        }
        ++count;
    }
    if(combined)std::printf("Combined effects replay %s: %u windows, %llu pixels, %llu different, maxChannel8=%u; exact alpha\n",
        qualification==1?"one-level qualification":"strict diagnostic",count,(unsigned long long)compared,(unsigned long long)different,maximum);
    else std::printf("Replay temporal screen: %u windows, %llu exact original-GL comparisons on recorded Vulkan sources\n",count,(unsigned long long)compared);
    const int requested=qEnvironmentVariableIntValue("MELONDS_WINDOW_HISTORY_EXPECTED_WINDOWS");
    return count==u32(requested>0?requested:8)&&(qualification!=2||!different)?0:1;
#endif
}
