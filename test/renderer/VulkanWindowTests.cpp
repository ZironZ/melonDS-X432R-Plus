// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "VulkanWindowCompositor.h"
#include "VulkanWindowPresenter.h"
#include "GPU_VulkanScanout.h"
#include "NDS.h"
#include "GPU_Soft.h"
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#include <QGuiApplication>
#include <QScreen>
#include <vulkan/vulkan_win32.h>
#endif

using namespace melonDS;

// Latch a palette change and a screen swap at scanline boundaries. Both
// completed GPU slots must remain readable after the second submission.
static bool CheckScanoutSlots()
{
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.SetRenderer(std::make_unique<VulkanScanoutRenderer>(*nds));
    auto* renderer = dynamic_cast<VulkanScanoutRenderer*>(&gpu.GetRenderer());
    if (!renderer) return false;
    RendererSettings settings {};
    settings.ScaleFactor = 1;
    renderer->SetRenderSettings(settings);
    const auto paint = [](GPU& gpu, unsigned slot)
    {
        auto& renderer = gpu.GetRenderer();
        gpu.ScreensEnabled = gpu.GPU2D_A.Enabled = gpu.GPU2D_B.Enabled = true;
        gpu.GPU2D_A.DispCnt = gpu.GPU2D_B.DispCnt = 1u << 16;
        gpu.WritePalette<u16>(0x400, 0x7c00);
        for (u32 y = 0; y < 192; ++y)
        {
            gpu.VCount = y;
            gpu.ScreenSwap = !slot && y % 3 != 2;
            gpu.WritePalette<u16>(0, !slot && y % 3 ? 0x03e0 : 0x001f);
            renderer.DrawScanline(y);
        }
        renderer.SwapBuffers();
    };
    auto reference = std::make_unique<NDS>();
    reference->Reset();
    reference->GPU.SetRenderer(std::make_unique<SoftRenderer>(*reference));
    std::vector<Vulkan::WindowPixels> frames[2];
    std::vector<u32> expected[2][2];
    for (unsigned slot : {0u, 1u})
    {
        paint(reference->GPU, slot);
        void* pixels[2] {};
        if (!reference->GPU.GetRenderer().GetFramebuffers(&pixels[0], &pixels[1])) return false;
        for (unsigned lcd : {0u, 1u})
        {
            const auto* p = static_cast<const u32*>(pixels[lcd]);
            expected[slot][lcd].assign(p, p + 256*192);
        }
        paint(gpu, slot);
        if (!renderer->GetWindowPixels(frames[slot]) || frames[slot].size() != 2) return false;
    }
    if (expected[0][0] == expected[1][0] || expected[0][1] == expected[1][1]) return false;
    auto& context = renderer->GetContext();
    Vulkan::Buffer host;
    if (!Vulkan::CreateHostBuffer(context, host, 256*192*4, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return false;
    bool ok = true;
    for (unsigned slot : {0u, 1u}) for (unsigned screen : {0u, 1u})
    {
        const auto& view = frames[slot][screen];
        Vulkan::Buffer source {};
        source.Handle = view.Buffer.buffer;
        source.Size = view.Buffer.offset + view.Buffer.range;
        if (!source.Handle || view.Width != 256 || view.Height != 192 || view.RowStride != 256 ||
            !Vulkan::ReadbackBuffer(context, source, host, view.Buffer.offset + view.FirstPixel*4, 256*192*4))
        {
            ok = false;
            continue;
        }
        const auto* pixels = static_cast<const u32*>(host.Mapped);
        for (u32 y = 0; y < 192; ++y)
        {
            const auto* row = expected[slot][screen].data() + y*256;
            if (!std::equal(row, row+256, pixels+y*256))
            {
                std::fprintf(stderr,"scanout slot %u LCD %u row %u got %08x expected %08x\n",
                             slot,screen,y,pixels[y*256],row[0]);
                ok = false;
                break;
            }
        }
    }
    Vulkan::DestroyBuffer(context.GetDevice(), host);
    return ok;
}

int RunVulkanWindowTests()
{
    Vulkan::Context context;
    if (!context.Init()) return 1;
    const auto device = context.GetDevice();
    Vulkan::WindowCompositor compositor(context);
    if (!compositor.Init()) return 1;
    Vulkan::Buffer cpu, gpu, readback;
    const u32 pixels[] = {0x12345678, 0xffabcdef, 0xff102030, 0xff405060, 0xff708090};
    bool ok = Vulkan::CreateHostBuffer(context, cpu, sizeof(pixels), VK_BUFFER_USAGE_TRANSFER_SRC_BIT) &&
              Vulkan::CreateDeviceBuffer(context, gpu, sizeof(pixels), VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) &&
              Vulkan::CreateHostBuffer(context, readback, 16*16*4, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    if (!ok) return 1;
    std::memcpy(cpu.Mapped, pixels, sizeof(pixels));
    VkCommandBufferAllocateInfo allocation {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocation.commandPool = context.GetCommandPool(); allocation.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; allocation.commandBufferCount = 1;
    VkCommandBuffer command;
    VkFence fence;
    VkFenceCreateInfo fenceInfo {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vkAllocateCommandBuffers(device, &allocation, &command) != VK_SUCCESS ||
        vkCreateFence(device, &fenceInfo, nullptr, &fence) != VK_SUCCESS) return 1;
    const auto render = [&](u32 width, u32 height, const std::vector<Vulkan::WindowPixels>& sources,
                            const std::vector<Vulkan::WindowQuad>& quads) {
        if (!compositor.Resize(width, height) || !compositor.Prepare(sources)) return false;
        vkResetCommandBuffer(command, 0);
        VkCommandBufferBeginInfo begin {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if (vkBeginCommandBuffer(command, &begin) != VK_SUCCESS) return false;
        VkBufferCopy copy {0,0,sizeof(pixels)};
        vkCmdCopyBuffer(command, cpu.Handle, gpu.Handle, 1, &copy);
        compositor.Record(command, quads);
        VkBufferImageCopy imageCopy {};
        imageCopy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}; imageCopy.imageExtent = {width,height,1};
        vkCmdCopyImageToBuffer(command, compositor.GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.Handle, 1, &imageCopy);
        VkMemoryBarrier host {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, nullptr, 0, nullptr);
        if (vkEndCommandBuffer(command) != VK_SUCCESS) return false;
        vkResetFences(device, 1, &fence);
        VkSubmitInfo submit {VK_STRUCTURE_TYPE_SUBMIT_INFO}; submit.commandBufferCount = 1; submit.pCommandBuffers = &command;
        return vkQueueSubmit(context.GetQueue(),1,&submit,fence) == VK_SUCCESS &&
               vkWaitForFences(device,1,&fence,VK_TRUE,UINT64_MAX) == VK_SUCCESS;
    };
    const auto expect = [&](u32 x, u32 y, u32 width, u32 expected, const char* label) {
        const u32 actual = static_cast<const u32*>(readback.Mapped)[y*width+x];
        if (actual != expected) { std::printf("%s (%u,%u): %08x != %08x\n",label,x,y,actual,expected); ok = false; }
    };
    Vulkan::WindowPixels source {{gpu.Handle,0,sizeof(pixels)},nullptr,2,2,1};
    Vulkan::WindowQuad quad {{2,1,6,1,2,5,6,5},0,false,true};
    ok &= render(8,6,{source},{quad});
    for (u32 y=0;y<6;++y) for (u32 x=0;x<8;++x)
        expect(x,y,8,x>=2 && x<6 && y>=1 && y<5 ? pixels[1+(y-1)/2*2+(x-2)/2] : 0xff000000,"GPU offset / clear / nearest");
    // A logical view can occupy only part of a wider GPU row. This crops
    // without a readback or a second packing copy in the renderer.
    Vulkan::WindowPixels cropped{{gpu.Handle,0,sizeof(pixels)},nullptr,2,2,0,3};
    Vulkan::WindowQuad cropQuad{{0,0,4,0,0,4,4,4},0,false,true};
    ok &= render(4,4,{cropped},{cropQuad});
    for(u32 y=0;y<4;++y)for(u32 x=0;x<4;++x)
        expect(x,y,4,pixels[(y/2)*3+x/2],"GPU padded-row view");
    cropped.CPU=pixels;
    ok &= render(4,4,{cropped},{cropQuad});
    for(u32 y=0;y<4;++y)for(u32 x=0;x<4;++x)
        expect(x,y,4,pixels[(y/2)*3+x/2],"CPU padded-row view");
    cropped.CPU=pixels;cropped.FirstPixel=1;cropped.RowStride=2;
    ok &= render(4,4,{cropped},{cropQuad});
    for(u32 y=0;y<4;++y)for(u32 x=0;x<4;++x)
        expect(x,y,4,pixels[1+(y/2)*2+x/2],"CPU offset view");
    cropped.CPU=nullptr;cropped.RowStride=3;
    ok &= !compositor.Prepare({cropped}); // final row exceeds the buffer
    cropped.FirstPixel=0;cropped.RowStride=1;
    ok &= !compositor.Prepare({cropped}); // pitch cannot be narrower than the view
    // The CPU path must preserve byte order and use the same source coordinates.
    source.CPU = pixels+1; source.FirstPixel = 0;
    quad.Corners = {4,0,4,4,0,0,0,4};
    ok &= render(4,4,{source},{quad});
    for (u32 y=0;y<4;++y) for (u32 x=0;x<4;++x)
        expect(x,y,4,pixels[1+(1-x/2)*2+y/2],"CPU rotated resize");
    // Interpolation at a 2x2 source's exact center and edge clamping.
    const u32 gradient[] = {0xff000000,0xff804020,0xff204080,0xffa080a0};
    source.CPU = gradient; quad.Corners = {0,0,3,0,0,3,3,3}; quad.Linear = true;
    ok &= render(3,3,{source},{quad});
    expect(0,0,3,gradient[0],"linear clamped edge");
    expect(1,1,3,0xff504050,"linear center");
    expect(2,2,3,gradient[3],"linear clamped edge");
    // An independent overlay is uploaded alongside the first source and blended.
    const u32 overlay = 0x80ffffff;
    Vulkan::WindowPixels osd {{},&overlay,1,1,0};
    Vulkan::WindowQuad over {{1,1,2,1,1,2,2,2},1,false,false};
    ok &= render(3,3,{source,osd},{quad,over});
    expect(1,1,3,0xffa8a0a8,"alpha overlay");
    // Empty layouts must clear the previous image, including after a resize.
    ok &= render(5,7,{},{});
    for (u32 y=0;y<7;++y) for (u32 x=0;x<5;++x) expect(x,y,5,0xff000000,"empty layout");
#ifdef _WIN32
    if (context.SupportsWindowPresentation()) {
        HWND window = CreateWindowExW(0,L"STATIC",L"melonDS Vulkan WSI test",WS_POPUP,0,0,8,6,nullptr,nullptr,GetModuleHandle(nullptr),nullptr);
        const auto create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(vkGetInstanceProcAddr(context.GetInstance(),"vkCreateWin32SurfaceKHR"));
        VkWin32SurfaceCreateInfoKHR info {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        info.hwnd = window; info.hinstance = GetModuleHandle(nullptr);
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        ok &= window && create && create(context.GetInstance(),&info,nullptr,&surface) == VK_SUCCESS;
        if (surface) {
            Vulkan::WindowPresenter presenter(context);
            bool wsi = presenter.Init(surface);
            source = {{gpu.Handle,0,sizeof(pixels)},nullptr,2,2,1};
            for (int iteration=0;iteration<4 && wsi;++iteration) {
                const u32 width = iteration&1 ? 10 : 8, height = iteration&1 ? 8 : 6;
                SetWindowPos(window,nullptr,0,0,width,height,SWP_NOACTIVATE|SWP_NOZORDER);
                quad = {{0,0,float(width),0,0,float(height),float(width),float(height)},0,false,true};
                for (int frame=0;frame<8 && wsi;++frame)
                    wsi = presenter.Present(width,height,iteration>=2,{source},{quad});
                std::vector<u32> actual; u32 w=0,h=0;
                wsi = wsi && presenter.Readback(actual,w,h) && w==width && h==height;
                for (u32 y=0;y<h && wsi;++y) for (u32 x=0;x<w;++x)
                    if (actual[y*w+x] != pixels[1+(y*2/h)*2+x*2/w]) wsi = false;
            }
            if(wsi){
                source = {{gpu.Handle,0,sizeof(pixels)},nullptr,2,2,1};
                quad = {{0,0,8,0,0,8,8,8},0,false,true,0.25f};
                SetWindowPos(window,nullptr,0,0,8,8,SWP_NOACTIVATE|SWP_NOZORDER);
                wsi=presenter.Present(8,8,false,{source},{quad});
                std::vector<u32> original,rotated;u32 w=0,h=0;
                wsi=wsi&&presenter.Readback(original,w,h)&&w==8&&h==8;
                auto turned=quad;turned.Corners={8,0,8,8,0,0,0,8};
                wsi=wsi&&presenter.Present(8,8,false,{source},{turned})&&presenter.Readback(rotated,w,h)&&w==8&&h==8;
                for(u32 y=0;y<8&&wsi;++y)for(u32 x=0;x<8;++x)
                    if(rotated[y*8+x]!=original[(7-x)*8+y])wsi=false;
                auto filtered=turned;filtered.Linear=true;
                wsi=wsi&&presenter.Present(8,8,false,{source},{filtered});
                auto temporal=source;temporal.TemporalMode=1;
                wsi=wsi&&presenter.Present(8,8,false,{temporal},{filtered})&&
                    presenter.Present(8,8,false,{source},{filtered});
                auto unsupported=quad;unsupported.Corners[0]=0.5f;
                // Reject before acquiring a swapchain image. A subsequent
                // qualified present must work without a signaled semaphore leak.
                wsi=wsi&&!presenter.Present(8,8,false,{source},{unsupported})&&
                    presenter.Present(8,8,false,{source},{quad});
            }
            ok &= wsi;
            std::puts(wsi ? "Vulkan Win32 swap/resize/vsync/readback passed" : "Vulkan Win32 WSI FAILED");
        }
        if (window) DestroyWindow(window);
    } else { std::puts("Vulkan WSI unavailable: maintenance1 not supported"); }
#endif
    ok &= CheckScanoutSlots();
    vkDestroyFence(device,fence,nullptr);
    vkFreeCommandBuffers(device,context.GetCommandPool(),1,&command);
    Vulkan::DestroyBuffer(device,cpu); Vulkan::DestroyBuffer(device,gpu); Vulkan::DestroyBuffer(device,readback);
    std::puts(ok ? "Vulkan window composition passed" : "Vulkan window composition FAILED");
    return ok ? 0 : 1;
}

// Sample the composed desktop at the marker window, independently of queue
// submission and swapchain fences. Run explicitly on an unobscured desktop.
int RunVulkanWindowIntervalTests()
{
#ifndef _WIN32
    return 77;
#else
    int argc=1;char name[]="vulkan-window-intervals";char* argv[]={name,nullptr};
    QGuiApplication app(argc,argv);
    Vulkan::Context context;
    if (!context.Init() || !context.SupportsWindowPresentation()) return 77;
    HWND window=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,L"STATIC",L"melonDS refresh marker",
        WS_POPUP,80,80,32,32,nullptr,nullptr,GetModuleHandle(nullptr),nullptr);
    if (!window) return 77;
    ShowWindow(window,SW_SHOWNOACTIVATE);
    VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    info.hwnd=window;info.hinstance=GetModuleHandle(nullptr);
    VkSurfaceKHR surface=VK_NULL_HANDLE;
    const auto create=reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(vkGetInstanceProcAddr(context.GetInstance(),"vkCreateWin32SurfaceKHR"));
    bool ok=create && create(context.GetInstance(),&info,nullptr,&surface)==VK_SUCCESS;
    {
        Vulkan::WindowPresenter presenter(context);
        ok=ok && presenter.Init(surface,reinterpret_cast<uintptr_t>(window));
        POINT position{12,12};ClientToScreen(window,&position);
        const Vulkan::WindowQuad quad{{0,0,32,0,0,32,32,32},0,false,true};
        bool cadence=true;
        DWM_TIMING_INFO initial{};initial.cbSize=sizeof(initial);DwmGetCompositionTimingInfo(nullptr,&initial);
        MONITORINFOEXA monitor{};monitor.cbSize=sizeof(monitor);GetMonitorInfoA(MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST),&monitor);
        const auto* screen=QGuiApplication::screenAt(QPoint(position.x,position.y));
        const double hz=screen ? screen->refreshRate() : 0;
        std::printf("DWM rate %u/%u, window monitor %s, Qt refresh %.4f Hz\n",initial.rateRefresh.uiNumerator,initial.rateRefresh.uiDenominator,monitor.szDevice,hz);
        if (!initial.rateRefresh.uiNumerator || !initial.rateRefresh.uiDenominator || hz<1)ok=false;
        for (bool fullscreen : {false,true})
        {
            RECT bounds{80,80,112,112};
            if (fullscreen) bounds=monitor.rcMonitor;
            const int w=bounds.right-bounds.left,h=bounds.bottom-bounds.top;
            if (!SetWindowPos(window,HWND_TOPMOST,bounds.left,bounds.top,w,h,SWP_NOACTIVATE))ok=false;
            position={12,12};ClientToScreen(window,&position);
            std::printf("Window cadence surface %dx%d\n",w,h);
            for(int interval : {2,3,20,1,2})
            {
                if (!ok) break;
                std::atomic<bool> running{true};
                struct Sample {u32 Index;u64 Refresh; s64 QPC;};
                std::vector<Sample> samples;
                std::thread observe([&] {
                    HDC dc=GetDC(nullptr);
                    while (running)
                    {
                        const auto pixel=GetPixel(dc,position.x,position.y);
                        DWM_TIMING_INFO t{};t.cbSize=sizeof(t);
                        if (pixel==CLR_INVALID || FAILED(DwmGetCompositionTimingInfo(nullptr,&t))) continue;
                        const u32 red=GetRValue(pixel);
                        if (GetGValue(pixel)!=71 || GetBValue(pixel)!=157 || red<41 || red>57) continue;
                        if (samples.empty() || samples.back().Index!=red) {
                            LARGE_INTEGER now;QueryPerformanceCounter(&now);samples.push_back({red,t.cRefresh,now.QuadPart});
                        }
                    }
                    ReleaseDC(nullptr,dc);
                });
                for (u32 frame=0; ok && frame<17; ++frame)
                {
                    const u32 color=0xFF00479Du | ((41u+frame)<<16);
                    const Vulkan::WindowPixels source{{},&color,1,1,0};
                    ok=presenter.Present(w,h,interval,{source},{quad},hz) && presenter.DidPresent() && presenter.Wait();
                }
                running=false; observe.join();
                std::vector<int> deltas;
                for(size_t i=1;i<samples.size();++i)
                    if(samples[i].Index==samples[i-1].Index+1)
                        deltas.push_back(int(samples[i].Refresh-samples[i-1].Refresh));
                std::printf("Desktop refreshes per marker change, interval %d:",interval);
                for(int d:deltas)std::printf(" %d",d);
                std::puts("");
                // DWM may omit refresh counters during a static desktop. Measure
                // elapsed time between actual observed marker changes as well.
                LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
                const double ticksPerRefresh=double(frequency.QuadPart)*initial.rateRefresh.uiDenominator/initial.rateRefresh.uiNumerator;
                std::vector<double> elapsed;
                for(size_t i=1;i<samples.size();++i) if(samples[i].Index==samples[i-1].Index+1)
                    elapsed.push_back((samples[i].QPC-samples[i-1].QPC)/ticksPerRefresh);
                std::printf("Observed marker durations in monitor periods, interval %d:",interval);
                for(auto value:elapsed)std::printf(" %.2f",value);
                std::puts("");
                std::sort(elapsed.begin(),elapsed.end());
                if(interval==1) continue; // The unpaced sampler can miss consecutive one-refresh markers.
                if(samples.size()<3 || elapsed.size()<8) {cadence=false;continue;}
                // Ignore the interval transition and evaluate steady-state cadence.
                const auto& first=samples[2];
                const auto& last=samples.back();
                const double average=(last.QPC-first.QPC)/(ticksPerRefresh*(last.Index-first.Index));
                std::printf("Observed mean %.3f refresh periods per frame\n",average);
                cadence=cadence && std::abs(average-interval)<0.25 && std::abs(elapsed[elapsed.size()/2]-interval)<0.55;
            }
        }
        ok=ok&&cadence;
    }
    DestroyWindow(window);
    return ok?0:1;
#endif
}
