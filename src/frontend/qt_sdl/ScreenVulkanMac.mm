// SPDX-License-Identifier: GPL-3.0-or-later
#include "ScreenVulkan.h"
#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

void* ScreenPanelVulkan::updateMetalLayer(void* nativeView, qreal scale, unsigned width, unsigned height)
{
    // Qt owns the NSView and its backing layer. Attach a separate drawable
    // on the GUI thread before passing it to the Vulkan presentation thread.
    NSView* view = static_cast<NSView*>(nativeView);
    view.wantsLayer = YES;
    if (!view.layer) return nullptr;
    CAMetalLayer* layer = static_cast<CAMetalLayer*>(MetalLayer);
    if (!layer)
    {
        layer = [[CAMetalLayer alloc] init];
        MetalLayer = layer;
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (layer.superlayer != view.layer)
        [view.layer addSublayer:layer];
    layer.frame = view.layer.bounds;
    layer.contentsScale = scale;
    if (width && height)
        layer.drawableSize = CGSizeMake(width, height);
    [CATransaction commit];
    return layer;
}

void ScreenPanelVulkan::releaseMetalLayer()
{
    CAMetalLayer* layer = static_cast<CAMetalLayer*>(MetalLayer);
    [layer removeFromSuperlayer];
    [layer release];
    MetalLayer = nullptr;
}
