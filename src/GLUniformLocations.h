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

#ifndef GL_UNIFORM_LOCATIONS_H
#define GL_UNIFORM_LOCATIONS_H

#include "OpenGLSupport.h"
#include <map>
#include <string>
#include <unordered_map>

namespace melonDS::OpenGL
{

// Owned by the renderer or scaler whose linked programs are being used.
// Clear before replacing programs, since GL can reuse a deleted program ID.
// Cache missing uniforms too, but always submit the current uniform values.
class UniformLocations
{
public:
    GLint Get(GLuint program, const char* name)
    {
        auto& names = Programs[program];
        auto it = names.find(name);
        if (it != names.end())
            return it->second;

        const GLint location = glGetUniformLocation(program, name);
        names.emplace(name, location);
        return location;
    }

    void Clear() { Programs.clear(); }

    void Set1i(GLuint program, const char* name, GLint x)
    {
        const GLint loc = Get(program, name);
        if (loc >= 0)
            glUniform1i(loc, x);
    }

    void Set2i(GLuint program, const char* name, GLint x, GLint y)
    {
        const GLint loc = Get(program, name);
        if (loc >= 0)
            glUniform2i(loc, x, y);
    }

    void Set2f(GLuint program, const char* name, GLfloat x, GLfloat y)
    {
        const GLint loc = Get(program, name);
        if (loc >= 0)
            glUniform2f(loc, x, y);
    }

private:
    std::unordered_map<GLuint, std::map<std::string, GLint, std::less<>>> Programs;
};

}

#endif
