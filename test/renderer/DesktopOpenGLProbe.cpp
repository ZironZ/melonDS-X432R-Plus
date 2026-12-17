// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

// Keep platform OpenGL headers separate from the renderer's GLAD loader.
#ifdef __APPLE__
#define GL_SILENCE_DEPRECATION
#include <OpenGL/OpenGL.h>

bool TestDesktopOpenGLAvailable()
{
    // Match the double-buffered, accelerated core profile requested by ContextAGL.
    const CGLPixelFormatAttribute attributes[] = {
        kCGLPFADoubleBuffer, kCGLPFAOpenGLProfile,
        static_cast<CGLPixelFormatAttribute>(kCGLOGLPVersion_3_2_Core),
        kCGLPFAAccelerated, static_cast<CGLPixelFormatAttribute>(0)
    };
    CGLPixelFormatObj format = nullptr;
    GLint count = 0;
    const auto result = CGLChoosePixelFormat(attributes, &format, &count);
    const bool available = result == kCGLNoError && format && count > 0;
    if (format) CGLReleasePixelFormat(format);
    return available;
}
#else
#include <QOpenGLContext>

bool TestDesktopOpenGLAvailable()
{
    QSurfaceFormat format;
    format.setVersion(3, 2);
    format.setProfile(QSurfaceFormat::CoreProfile);
    QOpenGLContext probe;
    probe.setFormat(format);
    return probe.create() && !probe.isOpenGLES() && probe.format().version() >= qMakePair(3, 2);
}
#endif
