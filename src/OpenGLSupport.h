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

#ifndef OPENGLSUPPORT_H
#define OPENGLSUPPORT_H

#include <stdio.h>
#include <string.h>

#include "Platform.h"
#include "ShaderCache.h"
#include "PlatformOGL.h"

namespace melonDS::OpenGL
{

// OpenGL normally has only a small finite set of sticky error flags, but a
// proxy/runtime can keep returning an error after its context is lost during
// window teardown. Never use an unbounded glGetError drain in a render path.
// Returns false if the error state did not quiesce within the finite GL set.
bool ClearErrors();

struct AttributeTarget
{
    const char* Name;
    u32 Location;
};


// Per-link state. A hit owns a normal linked GL program and follows the
// same uniform/sampler initialization as a fresh link.
class ProgramBinary
{
    ShaderCache::Key Id {};
    bool Missing = false;

public:
    bool Restore(GLuint program, const std::string& first, const std::string* second,
                 std::initializer_list<AttributeTarget> inputs,
                 std::initializer_list<AttributeTarget> outputs, const std::string& name);
    void Save(GLuint program) const;
};

bool CompileVertexFragmentProgram(GLuint& result,
    const std::string& vs, const std::string& fs,
    const std::string& name,
    const std::initializer_list<AttributeTarget>& vertexInAttrs,
    const std::initializer_list<AttributeTarget>& fragmentOutAttrs);

bool CompileComputeProgram(GLuint& result, const std::string& source, const std::string& name);

}

#endif // OPENGLSUPPORT_H
