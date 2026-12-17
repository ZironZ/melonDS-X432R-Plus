// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "OpenGLSupport.h"
#include "GraphicsPreparation.h"
#include <vector>

namespace melonDS::OpenGL
{
inline const char* ParallelCompilerFunction()
{
    if (!glGetStringi) return nullptr;
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    for (GLint i = 0; i < count; ++i)
    {
        const auto* extension = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, i));
        if (!extension) continue;
        if (!strcmp(extension, "GL_ARB_parallel_shader_compile")) return "glMaxShaderCompilerThreadsARB";
        if (!strcmp(extension, "GL_KHR_parallel_shader_compile")) return "glMaxShaderCompilerThreadsKHR";
    }
    return nullptr;
}

// Keep all GL calls on the current context. The driver can overlap links until
// Finish() checks their results. Output slots must outlive the batch.
class ProgramBatch
{
    struct Pending
    {
        GLuint* Output;
        GLuint Shaders[2];
        std::string Name;
        ProgramBinary Binary;
    };
    std::vector<Pending> Jobs;
    const bool Parallel = ParallelCompilerFunction() != nullptr;
    bool Failed = false;

    bool Submit(GLuint& output, const std::string& name, const std::string& first, const std::string* second,
                std::initializer_list<AttributeTarget> inputs, std::initializer_list<AttributeTarget> outputs)
    {
        if (!glCreateProgram || !glDeleteProgram || !glCreateShader || !glDeleteShader || !glLinkProgram)
            return false;
        Jobs.push_back({&output, {}, name, {}});
        auto& job = Jobs.back();
        output = glCreateProgram();
        if (!output) return false;
        if (job.Binary.Restore(output, first, second, inputs, outputs, name)) return true;
        for (int i = 0; i < (second ? 2 : 1); ++i)
        {
            const auto& source = i == 0 ? first : *second;
            const GLenum type = !second ? GL_COMPUTE_SHADER : i == 0 ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
            GLuint shader = job.Shaders[i] = glCreateShader(type);
            if (!shader) return false;
            const char* data = source.c_str();
            GLint length = GLint(source.size());
            glShaderSource(shader, 1, &data, &length);
            NotifyGraphicsPreparation();
            glCompileShader(shader);
            glAttachShader(output, shader);
        }
        for (const auto& binding : inputs)
            glBindAttribLocation(output, binding.Location, binding.Name);
        for (const auto& binding : outputs)
            glBindFragDataLocation(output, binding.Location, binding.Name);
        glLinkProgram(output);
        return true;
    }

public:
    ProgramBatch() = default;
    ProgramBatch(const ProgramBatch&) = delete;
    ProgramBatch& operator=(const ProgramBatch&) = delete;

    ~ProgramBatch()
    {
        // An incomplete batch may be abandoned on a settings change or a
        // failed program. Do not leave handles for the renderer to delete twice.
        for (const auto& job : Jobs)
        {
            for (auto shader : job.Shaders)
                if (shader) glDeleteShader(shader);
            if (*job.Output) glDeleteProgram(*job.Output);
            *job.Output = 0;
        }
    }

    bool Add(GLuint& output, const std::string& vs, const std::string& fs, const std::string& name,
             std::initializer_list<AttributeTarget> inputs, std::initializer_list<AttributeTarget> outputs)
    {
        if (!Parallel) return CompileVertexFragmentProgram(output, vs, fs, name, inputs, outputs);
        return Submit(output, name, vs, &fs, inputs, outputs);
    }

    bool AddCompute(GLuint& output, const std::string& source, const std::string& name)
    {
        Failed = Failed || !Submit(output, name, source, nullptr, {}, {});
        return !Failed;
    }

    bool Finish()
    {
        if (Failed) return false;
        for (const auto& job : Jobs)
        {
            GLint linked = GL_FALSE;
            glGetProgramiv(*job.Output, GL_LINK_STATUS, &linked);
            if (!linked)
            {
                char message[2048] = {};
                for (auto shader : job.Shaders)
                {
                    if (!shader) continue;
                    glGetShaderInfoLog(shader, sizeof(message), nullptr, message);
                    if (message[0]) Platform::Log(Platform::LogLevel::Error, "OpenGL: %s: %s\n", job.Name.c_str(), message);
                }
                glGetProgramInfoLog(*job.Output, sizeof(message), nullptr, message);
                Platform::Log(Platform::LogLevel::Error, "OpenGL: failed to link %s: %s\n", job.Name.c_str(), message);
                return false;
            }
        }
        for (const auto& job : Jobs)
        {
            job.Binary.Save(*job.Output);
            for (auto shader : job.Shaders)
            {
                if (!shader) continue;
                glDetachShader(*job.Output, shader);
                glDeleteShader(shader);
            }
        }
        Jobs.clear();
        return true;
    }
};
}
