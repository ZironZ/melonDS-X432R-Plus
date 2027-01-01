// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "EmuInstance.h"
#include "Screen.h"
#include "RendererBackend.h"
#include "VideoSettingsDialog.h"
#include "VulkanSupport.h"
#include "VulkanWindowSource.h"
#include "GPU_Soft.h"
#include "NDS.h"
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <cstdio>
#include <cmath>
#ifdef _WIN32
#include <windows.h>
#endif
#ifdef Q_OS_MACOS
bool TestDesktopOpenGLAvailable();
#endif

namespace
{
void Pump(int milliseconds)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (elapsed.elapsed() < milliseconds)
    {
        QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::msleep(5);
    }
}

bool Capture(MainWindow* window)
{
    auto* thread = window->getEmuInstance()->getEmuThread();
    for (int attempt = 0; attempt < 30; ++attempt)
    {
        Pump(100);
        if (!window->hasVulkanPresentation()) return false;
        // The existing render borrow keeps its owner thread idle while this
        // diagnostic makes an explicit CPU readback. Return it before GUI actions.
        thread->borrowGL();
        QImage image;
        const bool captured = window->capturePresentedWindow(image);
        thread->returnGL();
        if (!captured) continue;
#ifdef _WIN32
        RECT client {};
        if (!GetClientRect(reinterpret_cast<HWND>(window->centralWidget()->winId()), &client)) return false;
        if (image.width() != client.right-client.left || image.height() != client.bottom-client.top) continue;
#else
        const auto* panel = window->centralWidget();
        const auto scale = panel->devicePixelRatioF();
        if (image.width() != std::ceil(panel->width()*scale) || image.height() != std::ceil(panel->height()*scale)) continue;
#endif
        bool content = false;
        for (int y=0; y<image.height() && !content; ++y)
        {
            const auto* pixels = reinterpret_cast<const melonDS::u32*>(image.constScanLine(y));
            for (int x=0; x<image.width(); ++x) content |= (pixels[x] & 0xffffff) != 0;
        }
        if (content) return true;
    }
    return false;
}

// The idle splash screen never hands a live framebuffer to the Qt painter.
// Boot a small cartridge with both CPUs looping so that renderer replacement
// can happen between publishing a pair of screens and processing a repaint.
bool CheckLiveSwitch(MainWindow* window, QComboBox* renderer)
{
    QTemporaryDir files;
    if (!files.isValid()) return false;
    QByteArray rom(0x10000, '\0');
    for (int cpu = 0; cpu < 2; ++cpu)
    {
        char* header = rom.data() + 0x20 + cpu * 16;
        const quint32 offset = cpu ? 0x1000 : 0x200;
        const quint32 address = cpu ? 0x03800000 : 0x02000000;
        qToLittleEndian(offset, header);
        qToLittleEndian(address, header + 4);
        qToLittleEndian(address, header + 8);
        qToLittleEndian<quint32>(4, header + 12);
        qToLittleEndian<quint32>(0xeafffffe, rom.data() + offset); // b .
    }
    QFile cart(files.filePath("switch.nds"));
    if (!cart.open(QIODevice::WriteOnly) || cart.write(rom) != rom.size()) return false;
    cart.close();

    auto* instance = window->getEmuInstance();
    auto* thread = instance->getEmuThread();
    QString error;
    if (!thread->bootROM({cart.fileName()}, error)) return false;
    Pump(150);
    const QString state = files.filePath("switch.ml8");
    bool ok = thread->saveState(state) && thread->loadState(state, error);
    for (int target : {renderer3D_Software, renderer3D_Vulkan})
    {
        Pump(100);
        renderer->setCurrentIndex(renderer->findData(target));
        Pump(200);
        window->centralWidget()->repaint();
        thread->borrowGL();
        auto& current = instance->getNDS()->GPU.GetRenderer();
        const bool switched = target == renderer3D_Software
            ? dynamic_cast<melonDS::SoftRenderer*>(&current) != nullptr
            : dynamic_cast<melonDS::VulkanWindowSource*>(&current) != nullptr;
        thread->returnGL();
        ok = switched && instance->emuIsActive() && ok;
    }
    thread->emuStop(true);
    if (!ok) std::fprintf(stderr, "Live Vulkan/Software switch failed: %s\n", qPrintable(error));
    return ok;
}
}

int RunVulkanWindowLifecycleTests(MainWindow* window)
{
#if !defined(_WIN32) && !defined(Q_OS_LINUX) && !defined(Q_OS_MACOS)
    return 77;
#else
    auto* instance = window->getEmuInstance();
    auto& cfg = instance->getGlobalConfig();
    if (cfg.GetInt("Screen.DisplayMethod") != Config::DisplayAutomatic || instance->usesVulkanPresentation()) return 1;
    const auto fallback = qgetenv("MELONDS_TEST_VULKAN_FALLBACK");
    if (!fallback.isEmpty())
    {
        // Let selection succeed first. Losing the driver on the first draw
        // exercises the presentation fallback independently of startup probing.
        if (!RendererBackend::VulkanWindowAvailable()) return 77;
        if (!qputenv("VK_DRIVER_FILES", qgetenv("MELONDS_TEST_MISSING_ICD"))) return 1;
        cfg.SetInt("3D.Renderer", renderer3D_Vulkan);
        window->updateVideoSettings(true);
        QElapsedTimer timer;
        timer.start();
        while (window->hasVulkanPresentation() && timer.elapsed() < 5000) Pump(50);
        const auto notices = window->findChildren<QMessageBox*>();
        if (notices.size() != 1 || !notices.front()->isVisible() ||
            !notices.front()->text().contains("OpenGL display") ||
            !notices.front()->text().contains("next time")) return 1;
        notices.front()->close();
        window->updateVideoSettings(true);
        Pump(200);
        if (instance->emuIsActive())
        {
            auto* thread = instance->getEmuThread();
            thread->borrowGL();
            const bool stillVulkan = dynamic_cast<melonDS::VulkanWindowSource*>(&instance->getNDS()->GPU.GetRenderer()) != nullptr;
            thread->returnGL();
            if (!stillVulkan) return 1;
        }
        return !instance->usesVulkanPresentation() && !window->hasVulkanPresentation() &&
            window->hasOpenGL() && cfg.GetInt("Screen.DisplayMethod") == Config::DisplayAutomatic && cfg.GetInt("3D.Renderer") == renderer3D_Vulkan &&
            window->findChildren<QMessageBox*>().isEmpty() ? 0 : 1;
    }
    melonDS::Vulkan::Context probe;
    if (!probe.Init() || !probe.SupportsWindowPresentation()) return 77;
    probe.Reset();
    auto& win = window->getWindowConfig();
    win.SetBool("ScreenFilter",false);
    win.SetBool("ScreenSharpen",false);
    win.SetInt("ScreenSharpenStrength",0);
    win.SetBool("ScreenLCDGhosting",false);
    win.SetInt("ScreenLCDGhostingMode",0);
    cfg.SetBool("Screen.VSync",false);
    cfg.SetInt("3D.Renderer",renderer3D_Vulkan);
    window->updateVideoSettings(true);
    bool ok = Capture(window);
    for(int mode:{1,2})
    {
        win.SetInt("ScreenLCDGhostingMode",mode);window->updateVideoSettings(true);
        ok=window->hasVulkanPresentation()&&Capture(window)&&ok;
    }
    win.SetInt("ScreenLCDGhostingMode",0);window->updateVideoSettings(true);
    for (const auto size : {QSize(801,633),QSize(1030,777),QSize(511,803)})
    {
        window->resize(size);
        ok = Capture(window) && ok;
    }
    window->toggleFullscreen();
    ok = Capture(window) && ok;
    window->toggleFullscreen();
    ok = Capture(window) && ok;
    window->showMinimized();
    Pump(250);
    window->showNormal();
    ok = Capture(window) && ok;
#ifdef Q_OS_LINUX
    // Wayland can replace a widget's wl_surface when it is hidden and shown.
    window->centralWidget()->hide();
    Pump(100);
    window->centralWidget()->show();
    ok = Capture(window) && ok;
#endif

    instance->createWindow(1);
    auto* second = instance->getWindow(1);
    ok = second && Capture(second) && ok;
    instance->deleteWindow(1,true);
    Pump(100);
    ok = instance->getWindow(1) == nullptr && Capture(window) && ok;

    // Drive the same dialog and signals used by the Video Settings menu.
    if (!QMetaObject::invokeMethod(window, "onOpenVideoSettings")) return 1;
    auto* dialog = VideoSettingsDialog::currentDlg;
    if (!dialog) return 1;
    auto* display = dialog->findChild<QComboBox*>("cbxDisplayMethod");
    auto* renderer = dialog->findChild<QComboBox*>("cbxVideoRenderer");
    if (!display || !renderer) return 1;
    display->setCurrentIndex(Config::DisplayQt);
    ok = !window->hasVulkanPresentation() && !window->hasOpenGL() && ok;
#ifdef Q_OS_MACOS
    const bool checkGL = TestDesktopOpenGLAvailable();
    if (!checkGL)
        std::puts("No accelerated OpenGL 3.2 pixel format. Skipping only the OpenGL transitions.");
#else
    constexpr bool checkGL = true;
#endif
    if (checkGL)
    {
#ifdef OGLRENDERER_ENABLED
        for (int backend : {renderer3D_OpenGL, renderer3D_OpenGLCompute})
        {
            if (backend == renderer3D_OpenGLCompute && !window->supportsComputeShaders()) continue;
            renderer->setCurrentIndex(renderer->findData(backend));
            ok = cfg.GetInt("3D.Renderer") == backend && window->hasOpenGL() &&
                 !display->isEnabled() && cfg.GetInt("Screen.DisplayMethod") == Config::DisplayQt && ok;
        }
        renderer->setCurrentIndex(renderer->findData(renderer3D_Vulkan));
        ok = cfg.GetInt("3D.Renderer") == renderer3D_Vulkan && display->isEnabled() &&
             display->currentIndex() == Config::DisplayQt &&
             !window->hasVulkanPresentation() && !window->hasOpenGL() && ok;
#endif
        display->setCurrentIndex(Config::DisplayOpenGL);
        ok = window->hasOpenGL() && ok;
    }
    display->setCurrentIndex(Config::DisplayAutomatic);
    ok = Capture(window) && ok;
    if (!WideMelon::NeedsPresentation())
    {
        ok = CheckLiveSwitch(window, renderer) && ok;
        renderer->setCurrentIndex(renderer->findData(renderer3D_Software));
        ok = cfg.GetInt("3D.Renderer") == renderer3D_Software &&
             !window->hasVulkanPresentation() && !window->hasOpenGL() && ok;
        if (checkGL)
        {
            display->setCurrentIndex(Config::DisplayOpenGL);
            ok = window->hasOpenGL() && ok;
        }
    }
    dialog->reject();
    ok = cfg.GetInt("Screen.DisplayMethod") == Config::DisplayAutomatic && Capture(window) && ok;
    cfg.SetInt("3D.Renderer", renderer3D_Software);
    window->updateVideoSettings(true);
    std::puts(ok ? "Vulkan Qt resize/fullscreen/minimize/multiwindow/presenter lifecycle passed" : "Vulkan Qt lifecycle FAILED");
    return ok ? 0 : 1;
#endif
}
