/*
    Copyright 2016-2026 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#ifndef GPU2D_OPENGL_INTERNAL_H
#define GPU2D_OPENGL_INTERNAL_H

#include "OpenGLSupport.h"

namespace melonDS::GL2D
{

inline void glDefaultTexParams(GLenum target)
{
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

inline void SetUniform1iIfPresent(GLuint shader, const char* name, GLint value)
{
    const GLint loc = glGetUniformLocation(shader, name);
    if (loc >= 0)
        glUniform1i(loc, value);
}

inline void SetUniform2iIfPresent(GLuint shader, const char* name, GLint x, GLint y)
{
    const GLint loc = glGetUniformLocation(shader, name);
    if (loc >= 0)
        glUniform2i(loc, x, y);
}

}

#endif
