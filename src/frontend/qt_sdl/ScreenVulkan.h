// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef SCREENVULKAN_H
#define SCREENVULKAN_H

#include <QPointer>
#include <QTimer>
#include "Screen.h"
#include "VulkanWindowPresenter.h"

class ScreenPanelVulkan : public ScreenPanel
{
public:
    explicit ScreenPanelVulkan(QWidget* parent);
    static bool supportsPlatform();
    ~ScreenPanelVulkan() override;
    void drawScreen() override;
    void releasePresentation() override;
    bool capturePresentedWindow(QImage& image) override;
    void setSwapInterval(int interval);

protected:
    QPaintEngine* paintEngine() const override { return nullptr; }
    void paintEvent(QPaintEvent*) override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void setupScreenLayout() override;

private:
#ifdef Q_OS_MACOS
    void* MetalLayer = nullptr;
    void* updateMetalLayer(void* view, qreal scale, unsigned width, unsigned height);
    void releaseMetalLayer();
#endif
    struct Snapshot
    {
        WindowInfo Native;
        quintptr windowKey() const { return reinterpret_cast<quintptr>(Native.window_handle); }
        melonDS::u32 Width = 0, Height = 0;
        std::vector<melonDS::Vulkan::WindowQuad> Screens;
        std::vector<QImage> Images;
        std::vector<melonDS::Vulkan::WindowQuad> Overlays;
        bool Active = false, Drawable = true;
        bool MissingNativeSurface = false;
        int Interval = 0;
        double RefreshHz = 0;
        melonDS::u32 TemporalMode = 0;
    } State;
    QTimer OverlayTimer;
    void updateOverlayState();
    QPointer<QScreen> RefreshScreen;
    QMetaObject::Connection RefreshChanged;
    QMutex StateMutex;
    std::unique_ptr<melonDS::Vulkan::Context> IdleContext;
    std::unique_ptr<melonDS::Vulkan::WindowPresenter> IdlePresenter;
    bool Failed = false;
    bool FramePresented = false;
    void fallback();
};

#endif
