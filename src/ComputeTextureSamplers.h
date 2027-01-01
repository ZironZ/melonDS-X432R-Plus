// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "PlatformOGL.h"
#include "RendererSettings.h"
#include <algorithm>
#include <string_view>

namespace melonDS::OpenGL
{
inline bool HasSamplerAnisotropy()
{
    GLint major=0, minor=0, count=0;
    glGetIntegerv(GL_MAJOR_VERSION,&major);
    glGetIntegerv(GL_MINOR_VERSION,&minor);
    if (major>4 || (major==4 && minor>=6)) return true;
    glGetIntegerv(GL_NUM_EXTENSIONS,&count);
    for (GLint i=0; i<count; ++i)
    {
        const auto* name=glGetStringi(GL_EXTENSIONS,i);
        if (!name) continue;
        const std::string_view ext(reinterpret_cast<const char*>(name));
        if (ext=="GL_EXT_texture_filter_anisotropic" || ext=="GL_ARB_texture_filter_anisotropic")
            return true;
    }
    return false;
}

inline void ConfigureComputeSamplers(const GLuint* samplers, const RendererSettings::TextureFilterSettings& filter, bool manual = false)
{
    // GL 4.6 and both extensions share these tokens. The loader targets 4.3.
    constexpr GLenum MaxAnisotropy=0x84FF, TextureAnisotropy=0x84FE;
    const bool supported=HasSamplerAnisotropy();
    GLfloat limit=1;
    if (supported) glGetFloatv(MaxAnisotropy,&limit);
    for (unsigned i=0; i<9; ++i)
    {
        glSamplerParameteri(samplers[i], GL_TEXTURE_MIN_FILTER, filter.Filtered() ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST);
        glSamplerParameteri(samplers[i], GL_TEXTURE_MAG_FILTER, filter.Filtered() ? GL_LINEAR : GL_NEAREST);
        if (supported)
            glSamplerParameterf(samplers[i], TextureAnisotropy, std::max(1.f,std::min(manual ? 1.f : float(filter.MaxAnisotropy()),limit)));
    }
}
}
