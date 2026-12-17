// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ScreenVulkan.h"
#include <mutex>
#include "EmuInstance.h"
#include "EmuThread.h"
#include "Window.h"
#include "VulkanWindowSource.h"
#include "NDS.h"
#include "Platform.h"
#include "ScreenSharpen.h"
#include <QGuiApplication>
#include <QPainter>
#include <QMessageBox>
#include <QPlatformSurfaceEvent>
#include <QWindow>
#include <QScreen>
#include <cmath>

#ifdef _WIN32
#include <windows.h>
#include <vulkan/vulkan_win32.h>
#elif defined(Q_OS_MACOS)
#include <vulkan/vulkan_metal.h>
#elif defined(Q_OS_LINUX)
#include <X11/Xlib.h>
#include <vulkan/vulkan_xlib.h>
#ifdef WAYLAND_ENABLED
#include <vulkan/vulkan_wayland.h>
#endif
#undef Expose
#endif

using namespace melonDS;

namespace
{
VkSurfaceKHR CreateSurface(Vulkan::Context& context, const WindowInfo& window)
{
    const VkInstance instance = context.GetInstance();
    VkSurfaceKHR surface = VK_NULL_HANDLE;
#ifdef _WIN32
    const auto create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(vkGetInstanceProcAddr(instance,"vkCreateWin32SurfaceKHR"));
    if (!create) return VK_NULL_HANDLE;
    VkWin32SurfaceCreateInfoKHR info {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    info.hwnd = static_cast<HWND>(window.window_handle); info.hinstance = GetModuleHandle(nullptr);
    if (create(instance,&info,nullptr,&surface) != VK_SUCCESS) return VK_NULL_HANDLE;
#elif defined(Q_OS_MACOS)
    const auto create = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(vkGetInstanceProcAddr(instance, "vkCreateMetalSurfaceEXT"));
    if (!create || !window.surface_handle) return VK_NULL_HANDLE;
    VkMetalSurfaceCreateInfoEXT info {VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT};
    info.pLayer = static_cast<const CAMetalLayer*>(window.surface_handle);
    if (create(instance, &info, nullptr, &surface) != VK_SUCCESS) return VK_NULL_HANDLE;
#elif defined(Q_OS_LINUX)
    if (window.type == WindowInfo::Type::X11)
    {
        const auto create = reinterpret_cast<PFN_vkCreateXlibSurfaceKHR>(vkGetInstanceProcAddr(instance, "vkCreateXlibSurfaceKHR"));
        if (!create) return VK_NULL_HANDLE;
        VkXlibSurfaceCreateInfoKHR info {VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR};
        info.dpy = static_cast<Display*>(window.display_connection);
        info.window = reinterpret_cast<Window>(window.window_handle);
        if (create(instance, &info, nullptr, &surface) != VK_SUCCESS) return VK_NULL_HANDLE;
    }
#ifdef WAYLAND_ENABLED
    else if (window.type == WindowInfo::Type::Wayland)
    {
        const auto create = reinterpret_cast<PFN_vkCreateWaylandSurfaceKHR>(vkGetInstanceProcAddr(instance, "vkCreateWaylandSurfaceKHR"));
        if (!create) return VK_NULL_HANDLE;
        VkWaylandSurfaceCreateInfoKHR info {VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR};
        info.display = static_cast<wl_display*>(window.display_connection);
        info.surface = static_cast<wl_surface*>(window.window_handle);
        if (create(instance, &info, nullptr, &surface) != VK_SUCCESS) return VK_NULL_HANDLE;
    }
#endif
#endif
    return surface;
}
}

bool ScreenPanelVulkan::supportsPlatform()
{
#ifdef _WIN32
    return true;
#elif defined(Q_OS_MACOS)
    return QGuiApplication::platformName() == QStringLiteral("cocoa");
#elif defined(Q_OS_LINUX)
    const QString platform = QGuiApplication::platformName();
#ifdef WAYLAND_ENABLED
    if (platform.startsWith(QStringLiteral("wayland"))) return true;
#endif
    return platform == QStringLiteral("xcb");
#else
    return false;
#endif
}

ScreenPanelVulkan::ScreenPanelVulkan(QWidget* parent) : ScreenPanel(parent)
{
    setAutoFillBackground(false);
    setAttribute(Qt::WA_NativeWindow);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_PaintOnScreen);
    setAttribute(Qt::WA_KeyCompression,false);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(screenGetMinSize(1));
    State.RefreshHz = screen() ? screen()->refreshRate() : 0;
    State.Interval = emuInstance->getGlobalConfig().GetBool("Screen.VSync") ?
        std::clamp(emuInstance->getGlobalConfig().GetInt("Screen.VSyncInterval"),0,20) : 0;
    // Vulkan presents the LCDs on the emulation thread. Only overlay and
    // splash state need a periodic GUI update, independent of emulated FPS.
    OverlayTimer.setInterval(16);
    connect(&OverlayTimer, &QTimer::timeout, this, &ScreenPanelVulkan::updateOverlayState);
    mainWindow->installEventFilter(this);
}

ScreenPanelVulkan::~ScreenPanelVulkan()
{
    // Renderer-owned active presenters are released by MainWindow before its
    // native widget is destroyed. The idle device is independent of the console.
    IdlePresenter.reset(); IdleContext.reset();
#ifdef Q_OS_MACOS
    releaseMetalLayer();
#endif
}

void ScreenPanelVulkan::releasePresentation()
{
    {
        QMutexLocker lock(&StateMutex);
        if (!State.windowKey()) return;
    }
    auto* thread = emuInstance->getEmuThread();
    if (thread->isRunning() && QThread::currentThread() != thread) {
        // Pausing still redraws the window. Serialize queue/command-pool use and
        // retire the surface on its owner thread before Qt destroys the window.
        thread->deinitContext(mainWindow->getWindowID());
        return;
    }
    QMutexLocker render(&emuInstance->renderLock);
    QMutexLocker lock(&StateMutex);
    if (auto* nds = emuInstance->getNDS())
        if (auto* renderer = dynamic_cast<VulkanWindowSource*>(&nds->GPU.GetRenderer()))
            renderer->ReleaseWindowPresenter(State.windowKey());
    IdlePresenter.reset(); IdleContext.reset();
    State.Native = {};
    State.MissingNativeSurface = false;
}

bool ScreenPanelVulkan::event(QEvent* event)
{
#if defined(Q_OS_LINUX) && defined(WAYLAND_ENABLED)
    if (event->type() == QEvent::Hide && !event->spontaneous() &&
        QGuiApplication::platformName().startsWith(QStringLiteral("wayland")))
        releasePresentation();
#endif
    if (event->type() == QEvent::ParentAboutToChange ||
        (event->type() == QEvent::PlatformSurface &&
         static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed))
        releasePresentation();
    const bool result = ScreenPanel::event(event);
    if (event->type() == QEvent::Show) {
        OverlayTimer.start();
#ifdef Q_OS_LINUX
        // Qt delivers Show before Wayland has finished mapping the native child.
        QTimer::singleShot(0, this, &ScreenPanelVulkan::setupScreenLayout);
#endif
    }
    else if (event->type() == QEvent::Hide) OverlayTimer.stop();
    if (event->type() == QEvent::Show || event->type() == QEvent::ScreenChangeInternal || (event->type() == QEvent::WinIdChange && internalWinId())
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
        || event->type() == QEvent::DevicePixelRatioChange
#endif
       )
        setupScreenLayout();
    return result;
}

bool ScreenPanelVulkan::eventFilter(QObject* watched, QEvent* event)
{
#ifdef Q_OS_LINUX
    if (watched == windowHandle() && event->type() == QEvent::Expose && windowHandle()->isExposed())
        setupScreenLayout();
#endif
    if (event->type() == QEvent::PlatformSurface &&
        static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
        releasePresentation();
    if (watched == mainWindow && event->type() == QEvent::WindowStateChange) {
        QMutexLocker lock(&StateMutex);
        State.Drawable = !mainWindow->isMinimized();
    }
    return ScreenPanel::eventFilter(watched,event);
}

void ScreenPanelVulkan::setupScreenLayout()
{
    ScreenPanel::setupScreenLayout();
    if (windowHandle()) windowHandle()->installEventFilter(this);
    if (QScreen* current = screen(); current != RefreshScreen)
    {
        disconnect(RefreshChanged);
        RefreshScreen = current;
        if (current)
            RefreshChanged = connect(current, &QScreen::refreshRateChanged, this, [this](qreal hz) {
                QMutexLocker lock(&StateMutex);
                State.RefreshHz = hz;
            });
    }
    const auto factor = devicePixelRatioF();
    std::vector<Vulkan::WindowQuad> quads;
    for (int i=0;i<numScreens;++i) {
        Vulkan::WindowQuad quad; quad.Source = screenKind[i]; quad.Linear = filter;
        quad.Sharpen=ScreenEffects::SharpenAmount(sharpenStrength);
        const auto* matrix = screenMatrix[i];
        for (int corner=0;corner<4;++corner) {
            const float x = (corner&1)*256.f, y = (corner>>1)*192.f;
            quad.Corners[corner*2] = (matrix[0]*x+matrix[2]*y+matrix[4])*factor;
            quad.Corners[corner*2+1] = (matrix[1]*x+matrix[3]*y+matrix[5])*factor;
        }
        quads.push_back(quad);
    }
    auto native = isVisible() ? nativeWindowInfo() : std::nullopt;
    QMutexLocker lock(&StateMutex);
    if (State.windowKey() && (!native || native->window_handle != State.Native.window_handle))
    {
        // A new Wayland surface can belong to the same QWidget. Retire the
        // swapchain using its old key before publishing the replacement.
        lock.unlock();
        releasePresentation();
        lock.relock();
    }
    State.Width = u32(std::ceil(width()*factor)); State.Height = u32(std::ceil(height()*factor));
#ifdef Q_OS_MACOS
    if (native)
        native->surface_handle = updateMetalLayer(native->window_handle, factor, State.Width, State.Height);
#endif
    State.Screens = std::move(quads);
    State.TemporalMode=lcdGhostingMode;
    // Qt owns these handles. Snapshot them on the GUI thread for the presenter.
    State.RefreshHz = screen() ? screen()->refreshRate() : 0;
    State.Native = native.value_or(WindowInfo{});
    State.MissingNativeSurface = !native && isVisible() && windowHandle() && windowHandle()->isExposed();
}

void ScreenPanelVulkan::paintEvent(QPaintEvent*)
{
    updateOverlayState();
}

void ScreenPanelVulkan::updateOverlayState()
{
    osdUpdate();
    const bool active = emuInstance->getEmuThread()->emuIsActive();
    const float factor = devicePixelRatioF();
    std::vector<QImage> images;
    std::vector<Vulkan::WindowQuad> overlays;
    const auto add = [&](QImage image, float x, float y, float w, float h) {
        if (image.isNull()) return;
        Vulkan::WindowQuad quad {{x*factor,y*factor,(x+w)*factor,y*factor,x*factor,(y+h)*factor,(x+w)*factor,(y+h)*factor},u32(images.size()),false,false};
        images.push_back(image.convertToFormat(QImage::Format_ARGB32)); overlays.push_back(quad);
    };
    {
        QMutexLocker lock(&osdMutex);
        if (!active) {
            add(splashLogo.toImage(),splashPos[3].x(),splashPos[3].y(),192,192);
            for (int i=0;i<3;++i) add(splashText[i].bitmap,splashPos[i].x(),splashPos[i].y(),splashText[i].bitmap.width(),splashText[i].bitmap.height());
        }
        if (osdEnabled) {
            float y = 6;
            for (const auto& item : osdItems) {
                add(item.bitmap,6,y,item.bitmap.width(),item.bitmap.height()); y += item.bitmap.height();
            }
        }
    }
    // Presentation can hold this mutex while the driver builds a pipeline.
    // The next overlay tick can publish this snapshot without blocking Qt.
    std::unique_lock lock(StateMutex, std::try_to_lock);
    if (!lock.owns_lock()) return;
    State.Active = active; State.Images = std::move(images); State.Overlays = std::move(overlays);
    State.TemporalMode=lcdGhostingMode;
    for (auto& quad : State.Screens) {
        quad.Linear = filter;
        quad.Sharpen=ScreenEffects::SharpenAmount(sharpenStrength);
    }
}

void ScreenPanelVulkan::fallback()
{
    if (Failed) return;
    Failed = true;
    Platform::Log(Platform::LogLevel::Error,"Native Vulkan window failed; switching to OpenGL presentation\n");
    QMetaObject::invokeMethod(mainWindow,[window=mainWindow, panel=QPointer<ScreenPanelVulkan>(this)] {
        // Another window may already have switched all panels, or the user
        // may have chosen a different renderer before this GUI event ran.
        if (!panel || !window->getEmuInstance()->usesVulkanPresentation()) return;
        EmuInstance::disableNativeVulkanWindowForSession();
        window->updateVideoSettings(true);
        const QString message = window->hasOpenGL()
            ? tr("The native Vulkan window failed. melonDS is using OpenGL display for this session.")
            : tr("The native Vulkan window failed. melonDS is using the Qt display for this session.");
        auto* notice = new QMessageBox(QMessageBox::Warning, tr("Vulkan display unavailable"),
            message + QStringLiteral("\n\n") + tr("melonDS will try the native window again next time you start it with Vulkan selected."),
            QMessageBox::Ok, window);
        notice->setAttribute(Qt::WA_DeleteOnClose);
        notice->setWindowModality(Qt::NonModal);
        notice->show();
    },Qt::QueuedConnection);
}

bool ScreenPanelVulkan::capturePresentedWindow(QImage& image)
{
    QMutexLocker render(&emuInstance->renderLock);
    QMutexLocker lock(&StateMutex);
    auto* nds = emuInstance->getNDS();
    auto* renderer = nds ? dynamic_cast<VulkanWindowSource*>(&nds->GPU.GetRenderer()) : nullptr;
    auto* presenter = renderer ? renderer->FindWindowPresenter(State.windowKey()) : IdlePresenter.get();
    std::vector<u32> bgra; u32 width,height;
    // A minimized/unavailable drawable can skip drawScreen. Reading the last
    // compositor image would falsely label an older frame as the requested one.
    if (!FramePresented || !presenter)
    {
#ifdef _WIN32
        const auto root=GetAncestor(static_cast<HWND>(State.Native.window_handle),GA_ROOT);
        Platform::Log(Platform::LogLevel::Warn,"Vulkan window: native valid=%u visible=%u minimized=%u\n",
            root!=nullptr,IsWindowVisible(root)!=0,IsIconic(root)!=0);
#endif
        Platform::Log(Platform::LogLevel::Warn,
            "Vulkan window: exact capture unavailable (presented=%u presenter=%u failed=%u drawable=%u window=%llu extent=%ux%u)\n",
            FramePresented,presenter!=nullptr,Failed,State.Drawable,
            static_cast<unsigned long long>(State.windowKey()),State.Width,State.Height);
        return false;
    }
    if (!presenter->Readback(bgra,width,height)) return false;
    image = QImage(reinterpret_cast<const uchar*>(bgra.data()),width,height,QImage::Format_ARGB32).copy();
    return !image.isNull();
}

void ScreenPanelVulkan::setSwapInterval(int interval)
{
    QMutexLocker lock(&StateMutex);
    State.Interval = std::clamp(interval,0,20);
}

void ScreenPanelVulkan::drawScreen()
{
    // EmuInstance holds renderLock while dereferencing the published panel.
    QMutexLocker lock(&StateMutex);
    FramePresented = false;
#ifdef _WIN32
    // Qt's queued state snapshot can still say minimized after the native HWND
    // is restored. Recover only when it is actually visible and drawable; keep
    // normal frames free of extra window-system queries.
    if(!State.Drawable&&State.windowKey())
    {
        const auto root=GetAncestor(static_cast<HWND>(State.Native.window_handle),GA_ROOT);
        if(root&&IsWindowVisible(root)&&!IsIconic(root))State.Drawable=true;
    }
#endif
    if (Failed || !State.Drawable || !State.Width || !State.Height) return;
    if (!State.windowKey())
    {
        if (State.MissingNativeSurface) fallback();
        return;
    }
    auto* nds = emuInstance->getNDS();
    auto* renderer = nds ? dynamic_cast<VulkanWindowSource*>(&nds->GPU.GetRenderer()) : nullptr;
    Vulkan::WindowPresenter* presenter = nullptr;
    std::vector<Vulkan::WindowPixels> sources;
    std::vector<Vulkan::WindowQuad> quads;
    if (renderer) {
        IdlePresenter.reset(); IdleContext.reset();
        presenter = renderer->FindWindowPresenter(State.windowKey());
        if (!presenter) {
            auto surface = CreateSurface(renderer->GetContext(),State.Native);
            if (!renderer->AddWindowPresenter(State.windowKey(),surface)) { fallback(); return; }
            presenter = renderer->FindWindowPresenter(State.windowKey());
        }
        if (emuInstance->getEmuThread()->emuIsActive()) {
            if (!renderer->HasPresentableFrame()) return;
            if (!renderer->GetWindowPixels(sources)) { fallback(); return; }
            for(auto& source:sources){source.TemporalMode=State.TemporalMode;source.FrameNumber=nds->NumFrames;}
            quads = State.Screens;
        }
    } else {
        auto* thread = emuInstance->getEmuThread();
        if (thread->emuIsActive()) {
            // Switching renderers replaces the panel while paused. The new
            // renderer is installed on the next emulated frame.
            if (thread->emuIsRunning()) fallback();
            return;
        }
        if (!IdleContext) {
            IdleContext = std::make_unique<Vulkan::Context>();
            if (!IdleContext->Init()) { fallback(); return; }
            IdlePresenter = std::make_unique<Vulkan::WindowPresenter>(*IdleContext);
            if (!IdlePresenter->Init(CreateSurface(*IdleContext,State.Native),State.windowKey())) { fallback(); return; }
        }
        presenter = IdlePresenter.get();
    }
    const u32 firstOverlay = u32(sources.size());
    for (const auto& image : State.Images)
        sources.push_back({{},reinterpret_cast<const u32*>(image.constBits()),u32(image.width()),u32(image.height()),0});
    // The snapshot may lag an active/inactive transition by one GUI paint.
    if (State.Active == emuInstance->getEmuThread()->emuIsActive())
        for (auto quad : State.Overlays) { quad.Source += firstOverlay; quads.push_back(quad); }
    if (!presenter->Present(State.Width,State.Height,State.Interval,sources,quads,State.RefreshHz)) fallback();
    FramePresented = presenter->DidPresent();
    if (FramePresented) RecordScreenPresentationSwap(presenter->GetPresentUS());
}
