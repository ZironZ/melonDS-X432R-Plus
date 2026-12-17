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

#include "OpenGLSupport.h"
#include "GraphicsPreparation.h"

#include <algorithm>
#include <cstring>
#include <vector>

#define XXH_STATIC_LINKING_ONLY
#include "xxhash/xxhash.h"

namespace melonDS
{

using Platform::Log;
using Platform::LogLevel;

namespace OpenGL
{

bool ClearErrors()
{
    // GL defines fewer distinct error flags than this. If sixteen reads cannot
    // reach GL_NO_ERROR, the context/runtime is no longer behaving like an
    // ordinary live GL error queue (most notably during context teardown).
    for (int i = 0; i < 16; i++)
    {
        if (glGetError() == GL_NO_ERROR)
            return true;
    }
    return false;
}

// Include every input to the linker, including bindings made outside GLSL.
// Separate stages and strings by length. A shader's debug name is immaterial.
bool ProgramBinary::Restore(GLuint program, const std::string& first, const std::string* second,
                            std::initializer_list<AttributeTarget> inputs,
                            std::initializer_list<AttributeTarget> outputs, const std::string& name)
{
    if (!glProgramBinary || !glGetProgramBinary || !glProgramParameteri ||
        !glGetIntegerv || !glGetString || !ShaderCache::Available())
        return false;

    GLint count = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &count);
    if (count <= 0 || count > 256) return false;

    XXH3_state_t state{};
    XXH3_128bits_reset(&state);
    auto add = [&](const void* data, size_t size) {
        XXH3_128bits_update(&state, &size, sizeof(size));
        XXH3_128bits_update(&state, data, size);
    };
    for (GLenum query : {GL_VENDOR, GL_RENDERER, GL_VERSION, GL_SHADING_LANGUAGE_VERSION})
    {
        const auto* text = reinterpret_cast<const char*>(glGetString(query));
        if (!text) return false;
        add(text, std::strlen(text));
    }
    GLint profile = 0, flags = 0;
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
    glGetIntegerv(GL_CONTEXT_FLAGS, &flags);
    const GLint recipe[] = {1, profile, flags, second ? GL_VERTEX_SHADER : GL_COMPUTE_SHADER};
    add(recipe, sizeof(recipe));
    add(first.data(), first.size());
    if (second) add(second->data(), second->size());
    for (const auto& bindings : {inputs, outputs})
    {
        const size_t n = bindings.size();
        add(&n, sizeof(n));
        for (const auto& binding : bindings)
        {
            add(&binding.Location, sizeof(binding.Location));
            add(binding.Name, std::strlen(binding.Name));
        }
    }
    const auto hash = XXH3_128bits_digest(&state);
    Id = {hash.low64, hash.high64};
    const auto bytes = ShaderCache::Read(ShaderCache::Backend::OpenGL, Id);
    if (bytes.size() > sizeof(GLenum))
    {
        GLenum format;
        std::memcpy(&format, bytes.data(), sizeof(format));
        std::vector<GLint> formats(count);
        glGetIntegerv(GL_PROGRAM_BINARY_FORMATS, formats.data());
        if (std::find(formats.begin(), formats.end(), GLint(format)) != formats.end())
        {
            NotifyGraphicsPreparation();
            glProgramBinary(program, format, bytes.data()+sizeof(format), GLsizei(bytes.size()-sizeof(format)));
            GLint linked = GL_FALSE;
            glGetProgramiv(program, GL_LINK_STATUS, &linked);
            if (linked == GL_TRUE) return true;
            Log(LogLevel::Warn, "OpenGL: driver rejected cached %s, recompiling from source\n", name.c_str());
            ClearErrors();
        }
    }
    // The program has no attached shaders yet. A failed binary link can
    // be relinked from source, including its original attribute bindings.
    glProgramParameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    Missing = true;
    return false;
}

void ProgramBinary::Save(GLuint program) const
{
    if (!Missing) return;
    GLint size = 0;
    glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &size);
    if (size <= 0 || size_t(size) > ShaderCache::MaxEntryBytes - sizeof(GLenum)) return;
    std::vector<u8> bytes(sizeof(GLenum) + size);
    GLenum format = 0;
    GLsizei written = 0;
    glGetProgramBinary(program, size, &written, &format, bytes.data()+sizeof(format));
    if (written <= 0 || written > size) return;
    std::memcpy(bytes.data(), &format, sizeof(format));
    ShaderCache::Write(ShaderCache::Backend::OpenGL, Id, bytes.data(), sizeof(format)+written);
}

bool CompilerShader(GLuint& id, const std::string& source, const std::string& name, const std::string& type)
{
    int res;

    if (!glCreateShader)
    {
        Log(LogLevel::Error, "OpenGL: Cannot build shader program, OpenGL hasn't been loaded\n");
        return false;
    }

    const char* sourceC = source.c_str();
    int len = source.length();
    glShaderSource(id, 1, &sourceC, &len);

    NotifyGraphicsPreparation();
    glCompileShader(id);

    glGetShaderiv(id, GL_COMPILE_STATUS, &res);
    if (res != GL_TRUE)
    {
        glGetShaderiv(id, GL_INFO_LOG_LENGTH, &res);
        if (res < 1) res = 1024;
        char* log = new char[res+1];
        glGetShaderInfoLog(id, res+1, NULL, log);
        Log(LogLevel::Error, "OpenGL: failed to compile %s shader %s: %s\n", type.c_str(), name.c_str(), log);
        Log(LogLevel::Debug, "shader source:\n--\n%s\n--\n", source.c_str());
        delete[] log;

        return false;
    }

    return true;
}

bool LinkProgram(GLuint& result, GLuint* ids, int numIds)
{
    int res;

    if (!glLinkProgram)
    {
        Log(LogLevel::Error, "OpenGL: Cannot link shader program, OpenGL hasn't been loaded\n");
        return false;
    }

    for (int i = 0; i < numIds; i++)
    {
        glAttachShader(result, ids[i]);
    }

    glLinkProgram(result);

    for (int i = 0; i < numIds; i++)
        glDetachShader(result, ids[i]);

    glGetProgramiv(result, GL_LINK_STATUS, &res);
    if (res != GL_TRUE)
    {
        glGetProgramiv(result, GL_INFO_LOG_LENGTH, &res);
        if (res < 1) res = 1024;
        char* log = new char[res+1];
        glGetProgramInfoLog(result, res+1, NULL, log);
        Log(LogLevel::Error, "OpenGL: failed to link shader program: %s\n", log);
        delete[] log;

        return false;
    }

    return true;
}

bool CompileComputeProgram(GLuint& result, const std::string& source, const std::string& name)
{
    result = 0;
    if (!glCreateProgram || !glDeleteProgram || !glCreateShader || !glDeleteShader)
        return false;
    result = glCreateProgram();
    if (!result) return false;

    ProgramBinary binary;
    if (binary.Restore(result, source, nullptr, {}, {}, name)) return true;

    GLuint shader = 0;
    bool linkingSucess = false;

    shader = glCreateShader(GL_COMPUTE_SHADER);
    if (!shader) goto error;

    if (!CompilerShader(shader, source, name, "compute"))
        goto error;

    linkingSucess = LinkProgram(result, &shader, 1);

error:
    if (shader) glDeleteShader(shader);

    if (!linkingSucess)
    {
        glDeleteProgram(result);
        result = 0;
    }
    else binary.Save(result);

    return linkingSucess;
}

bool CompileVertexFragmentProgram(GLuint& result,
    const std::string& vs, const std::string& fs,
    const std::string& name,
    const std::initializer_list<AttributeTarget>& vertexInAttrs,
    const std::initializer_list<AttributeTarget>& fragmentOutAttrs)
{
    result = 0;
    if (!glCreateProgram || !glDeleteProgram || !glCreateShader || !glDeleteShader)
        return false;
    ProgramBinary binary;
    result = glCreateProgram();
    if (!result) return false;
    if (binary.Restore(result, vs, &fs, vertexInAttrs, fragmentOutAttrs, name)) return true;
    GLuint shaders[2] =
    {
        glCreateShader(GL_VERTEX_SHADER),
        glCreateShader(GL_FRAGMENT_SHADER)
    };
    bool linkingSucess = false;

    if (!shaders[0] || !shaders[1])
        goto error;

    if (!CompilerShader(shaders[0], vs, name, "vertex"))
        goto error;

    if (!CompilerShader(shaders[1], fs, name, "fragment"))
        goto error;


    for (const AttributeTarget& target : vertexInAttrs)
    {
        glBindAttribLocation(result, target.Location, target.Name);
    }
    for (const AttributeTarget& target : fragmentOutAttrs)
    {
        glBindFragDataLocation(result, target.Location, target.Name);
    }

    linkingSucess = LinkProgram(result, shaders, 2);
    if (linkingSucess) binary.Save(result);

error:
    if (shaders[1]) glDeleteShader(shaders[1]);
    if (shaders[0]) glDeleteShader(shaders[0]);

    if (!linkingSucess)
    {
        if (result) glDeleteProgram(result);
        result = 0;
    }

    return linkingSucess;
}

}

}
