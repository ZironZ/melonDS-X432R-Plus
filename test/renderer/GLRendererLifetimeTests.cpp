// Copyright 2026 ZironZ
// SPDX-License-Identifier: GPL-3.0-or-later

#include "frontend/glad/glad.h"
#include <QOffscreenSurface>
#include <QScopedValueRollback>
#include <QTemporaryDir>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include "NDS.h"
#include "Savestate.h"
#include "GPU_ColorOp.h"
#include "LocalizedOBJPresentation.h"
#include "WindowedAffineEdge.h"
#include "TextBGScanline.h"
#include "LiveAffineScene.h"
#include "SSAOTestScene.h"
#include "GPU_OpenGL.h"
#include "OpenGLProgramBatch.h"
#include "GPU_Soft.h"
#include "WideMelon.h"
#include "WideCaptureLayout.h"

extern QString emuDirectory;

namespace
{
void Check(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

// Intercept the real GL entry points, rather than mocking renderer behavior.
// Each namespace has its own live-name set. Zero is harmless; deleting any
// other untracked name is an error, including a duplicate or borrowed name.
struct Names
{
    const char* Label;
    std::set<GLuint> Live;
    size_t Created = 0;
    void Add(GLuint id) { if (id) { Check(Live.insert(id).second, "duplicate live GL allocation"); ++Created; } }
    void Remove(GLuint id)
    {
        if (id && !Live.erase(id))
            throw std::runtime_error(std::string("invalid/double deletion: ") + Label + " " + std::to_string(id));
    }
};
Names Textures{"texture"}, Buffers{"buffer"}, Framebuffers{"framebuffer"},
      VertexArrays{"vertex array"}, Samplers{"sampler"}, Queries{"query"}, Programs{"program"}, Shaders{"shader"};

#define TRACK_ARRAY(Suffix, State) \
    auto RealGen##Suffix = glad_glGen##Suffix; \
    auto RealDelete##Suffix = glad_glDelete##Suffix; \
    void APIENTRY Gen##Suffix(GLsizei count, GLuint* ids) \
    { RealGen##Suffix(count, ids); for (int i = 0; i < count; ++i) State.Add(ids[i]); } \
    void APIENTRY Delete##Suffix(GLsizei count, const GLuint* ids) \
    { for (int i = 0; i < count; ++i) State.Remove(ids[i]); RealDelete##Suffix(count, ids); }
TRACK_ARRAY(Textures, Textures)
TRACK_ARRAY(Buffers, Buffers)
TRACK_ARRAY(Framebuffers, Framebuffers)
TRACK_ARRAY(VertexArrays, VertexArrays)
TRACK_ARRAY(Samplers, Samplers)
TRACK_ARRAY(Queries, Queries)
#undef TRACK_ARRAY

auto RealCreateShader = glad_glCreateShader;
auto RealDeleteShader = glad_glDeleteShader;
auto RealCreateProgram = glad_glCreateProgram;
auto RealDeleteProgram = glad_glDeleteProgram;
auto RealCompileShader = glad_glCompileShader;
auto RealLinkProgram = glad_glLinkProgram;
int FailCompileAt = 0, CompileCalls = 0;
bool FailLink = false, FailCreateShader = false, FailCreateProgram = false;
auto RealGetIntegerv = glad_glGetIntegerv;
auto RealCheckFramebufferStatus = glad_glCheckFramebufferStatus;
int TextureLimitQueries = 0, FramebufferChecks = 0;
bool FailTextureLimit = false, FailFramebufferCheck = false;
void APIENTRY GetIntegerv(GLenum name, GLint* value)
{
    if (name == GL_MAX_TEXTURE_SIZE)
    {
        ++TextureLimitQueries;
        if (FailTextureLimit)
        {
            *value = 0;
            return;
        }
    }
    RealGetIntegerv(name, value);
}

GLenum APIENTRY CheckFramebufferStatus(GLenum target)
{
    ++FramebufferChecks;
    return FailFramebufferCheck ? GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT : RealCheckFramebufferStatus(target);
}

auto RealDrawArrays = glad_glDrawArrays;
size_t DrawArraysCalls = 0;
void APIENTRY DrawArrays(GLenum mode, GLint first, GLsizei count)
{
    ++DrawArraysCalls;
    RealDrawArrays(mode, first, count);
}

auto RealReadPixels = glad_glReadPixels;
size_t CaptureReadbacks = 0;
void APIENTRY ReadPixels(GLint x, GLint y, GLsizei width, GLsizei height,
                         GLenum format, GLenum type, void* pixels)
{
    if (type == GL_UNSIGNED_SHORT_1_5_5_5_REV)
        ++CaptureReadbacks;
    RealReadPixels(x, y, width, height, format, type, pixels);
}

auto RealTexSubImage2D = glad_glTexSubImage2D;
struct UploadRectangle { GLint Y; GLsizei Width, Height; };
bool CollectVRAMUploads = false;
std::vector<UploadRectangle> VRAMUploads;
void APIENTRY TexSubImage2D(GLenum target, GLint level, GLint x, GLint y,
                           GLsizei width, GLsizei height, GLenum format,
                           GLenum type, const void* data)
{
    if (CollectVRAMUploads)
    {
        Check(target == GL_TEXTURE_2D && format == GL_RED_INTEGER && type == GL_UNSIGNED_BYTE,
              "BG upload format");
        VRAMUploads.push_back({y,width,height});
    }
    RealTexSubImage2D(target,level,x,y,width,height,format,type,data);
}

auto RealTexImage2D = glad_glTexImage2D;
bool FailScratchAllocation = false;
size_t TextureStorageCalls = 0;
auto RealBufferSubData = glad_glBufferSubData;
size_t UniformUploadsCount = 0;
void APIENTRY BufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data)
{
    if (target == GL_UNIFORM_BUFFER)
        ++UniformUploadsCount;
    RealBufferSubData(target, offset, size, data);
}
void APIENTRY TexImage2D(GLenum target, GLint level, GLint format, GLsizei width,
                        GLsizei height, GLint border, GLenum inputFormat,
                        GLenum type, const void* data)
{
    ++TextureStorageCalls;
    // Produce a real GL allocation error, then verify production cleans up.
    RealTexImage2D(target, level, format, FailScratchAllocation ? -1 : width,
                   height, border, inputFormat, type, data);
}

GLuint APIENTRY CreateShader(GLenum type)
{
    if (FailCreateShader) return 0;
    GLuint id = RealCreateShader(type); Shaders.Add(id); return id;
}
void APIENTRY DeleteShader(GLuint id) { Shaders.Remove(id); RealDeleteShader(id); }
GLuint APIENTRY CreateProgram()
{
    if (FailCreateProgram) return 0;
    GLuint id = RealCreateProgram(); Programs.Add(id); return id;
}
void APIENTRY DeleteProgram(GLuint id) { Programs.Remove(id); RealDeleteProgram(id); }
void APIENTRY CompileShader(GLuint id)
{
    if (++CompileCalls == FailCompileAt)
    {
        const char* invalid = "#version 430 core\n deliberate compilation failure";
        glShaderSource(id, 1, &invalid, nullptr);
    }
    RealCompileShader(id);
}
void APIENTRY LinkProgram(GLuint id)
{
    if (FailLink)
    {
        // Linking a program without attached shaders must fail.
        GLuint attached[8]{};
        GLsizei count = 0;
        glGetAttachedShaders(id, 8, &count, attached);
        for (int i = 0; i < count; ++i) glDetachShader(id, attached[i]);
        RealLinkProgram(id);
        // The helper will detach its inputs after linking.
        for (int i = 0; i < count; ++i) glAttachShader(id, attached[i]);
    }
    else RealLinkProgram(id);
}

void InstallHooks()
{
#define HOOK(Name) Real##Name = glad_gl##Name; glad_gl##Name = Name
    HOOK(GenTextures); HOOK(DeleteTextures);
    HOOK(GenBuffers); HOOK(DeleteBuffers);
    HOOK(GenFramebuffers); HOOK(DeleteFramebuffers);
    HOOK(GenVertexArrays); HOOK(DeleteVertexArrays);
    HOOK(GenSamplers); HOOK(DeleteSamplers);
    HOOK(GenQueries); HOOK(DeleteQueries);
    HOOK(CreateShader); HOOK(DeleteShader);
    HOOK(CreateProgram); HOOK(DeleteProgram);
    HOOK(CompileShader); HOOK(LinkProgram);
    HOOK(TexImage2D); HOOK(BufferSubData); HOOK(DrawArrays); HOOK(TexSubImage2D);
    HOOK(ReadPixels); HOOK(GetIntegerv); HOOK(CheckFramebufferStatus);
#undef HOOK
}

void CheckReleased(const char* phase)
{
    glUseProgram(0); // A deleted current program remains alive until unbound.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindVertexArray(0);
    glFinish();
    for (auto* state : {&Textures, &Buffers, &Framebuffers, &VertexArrays, &Samplers, &Queries, &Programs, &Shaders})
        if (!state->Live.empty())
            throw std::runtime_error(std::string(phase) + ": leaked " + std::to_string(state->Live.size()) + " " + state->Label);
    Check(glGetError() == GL_NO_ERROR, "GL error during lifetime test");
    std::printf("[GL lifetime] %s: all resources released\n", phase);
    std::fflush(stdout);
}

template<class T, class... Args>
void PoisonedConstruction(Args&&... args)
{
    void* storage = ::operator new(sizeof(T));
    std::memset(storage, 0xA5, sizeof(T));
    T* value = new (storage) T(std::forward<Args>(args)...);
    value->~T();
    ::operator delete(storage);
}

int RejectedBinaries = 0;
void APIENTRY RejectBinary(GLuint, GLenum, const void*, GLsizei)
{
    // A newly created program stays unlinked, just like a rejected binary.
    ++RejectedBinaries;
}

void TestProgramBinaries()
{
    using namespace melonDS::OpenGL;
    QTemporaryDir dir;
    Check(dir.isValid(), "temporary program cache directory");
    QScopedValueRollback<QString> restoreDirectory(emuDirectory, dir.path());
    const std::string vs = "#version 430 core\nin vec4 pos; void main(){gl_Position=pos;}";
    const std::string fs = "#version 430 core\nout vec4 color; void main(){color=vec4(1);}";
    const std::string cs = "#version 430 core\nlayout(local_size_x=1) in; void main(){}";
    auto graphics = [&](GLuint attr, GLuint output, const std::string& source)
    {
        const int before = CompileCalls;
        GLuint program = 0;
        Check(CompileVertexFragmentProgram(program, vs, source, "graphics",
              {{"pos",attr}}, {{"color",output}}), "binary graphics program");
        Check(glGetAttribLocation(program, "pos") == GLint(attr) &&
              glGetFragDataLocation(program, "color") == GLint(output), "restored bindings");
        glDeleteProgram(program);
        return CompileCalls - before;
    };
    {
        QScopedValueRollback<PFNGLPROGRAMBINARYPROC> missing(glad_glProgramBinary, nullptr);
        Check(graphics(0,0,fs) == 2, "no binary support falls back to source");
    }
    GLint formats = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
    if (!formats) return;

    Check(graphics(0,0,fs) == 2, "first link");
    Check(graphics(0,0,fs) == 0, "graphics binary hit");
    Check(graphics(1,0,fs) == 2 && graphics(1,1,fs) == 2, "both binding sets invalidate");
    Check(graphics(1,1,fs+"\n") == 2, "source edit invalidates");
    {
        QScopedValueRollback<PFNGLPROGRAMBINARYPROC> reject(glad_glProgramBinary, RejectBinary);
        Check(graphics(0,0,fs) == 2 && RejectedBinaries == 1, "rejected binary recompiles");
    }
    Check(graphics(0,0,fs) == 0, "recompiled entry is reusable");
    GLuint a = 0, b = 0;
    const int before = CompileCalls;
    {
        ProgramBatch batch;
        Check(batch.Add(a,vs,fs,"graphics",{{"pos",0}},{{"color",0}}) &&
              batch.AddCompute(b,cs,"compute") && batch.Finish(), "mixed hit and source batch");
        Check(CompileCalls == before+1, "only missing program compiled");
        glDeleteProgram(a);
        glDeleteProgram(b);
    }
    {
        ProgramBatch batch;
        Check(batch.AddCompute(b,cs,"cached compute") && batch.Finish(), "compute binary hit");
        glDeleteProgram(b);
        Check(CompileCalls == before+1, "no compile on warm batch");
    }
    Check(CompileComputeProgram(b,cs,"serial compute") && CompileCalls == before+1,
          "serial compute reuses a parallel program");
    glDeleteProgram(b);
    {
        ProgramBatch batch;
        Check(batch.AddCompute(b,cs,"abandoned"), "abandoned cached program");
    }
    Check(!b, "abandoned hit released");
    CheckReleased("program binary cache, mixed batches, rejection and fallback");
}

void TestUniformLocations()
{
    static int queries;
    queries = 0;
    QScopedValueRollback<PFNGLGETUNIFORMLOCATIONPROC> hook(glad_glGetUniformLocation,
        [](GLuint program, const GLchar* name) -> GLint {
            ++queries;
            return std::strcmp(name, "unused") == 0 ? -1 : static_cast<GLint>(program);
        });

    melonDS::OpenGL::UniformLocations first, second;
    std::string name = "size";
    Check(first.Get(1, name.c_str()) == 1, "initial uniform lookup");
    name = "unused";
    Check(first.Get(1, name.c_str()) == -1 && first.Get(1, "unused") == -1 &&
          first.Get(1, "size") == 1 && queries == 2, "cache names by value including absent uniforms");
    Check(first.Get(2, "size") == 2 && second.Get(1, "size") == 1 && queries == 4,
          "separate uniforms by program and renderer");
    first.Clear();
    Check(first.Get(1, "size") == 1 && queries == 5, "refresh uniforms on program ID reuse");
}

void TestShaderHelpers()
{
    const std::string vs = "#version 430 core\nvoid main(){gl_Position=vec4(0);}";
    const std::string fs = "#version 430 core\nout vec4 color; void main(){color=vec4(1);}";
    const std::string cs = "#version 430 core\nlayout(local_size_x=1) in; void main(){}";
    auto createProgram = glad_glCreateProgram;
    glad_glCreateProgram = nullptr;
    GLuint missing = 0xA5A5A5A5;
    Check(!melonDS::OpenGL::CompileComputeProgram(missing, cs, "unloaded") && missing == 0,
          "compute helper without loaded entry points");
    missing = 0xA5A5A5A5;
    Check(!melonDS::OpenGL::CompileVertexFragmentProgram(missing, vs, fs, "unloaded", {}, {}) && missing == 0,
          "graphics helper without loaded entry points");
    glad_glCreateProgram = createProgram;
    for (bool compute : {false, true})
    {
        for (int failure = 0; failure < 6; ++failure)
        {
            CompileCalls = 0;
            FailCompileAt = failure < 2 ? failure + 1 : 0;
            FailLink = failure == 2;
            FailCreateShader = failure == 3;
            FailCreateProgram = failure == 4;
            if (compute && failure == 1) continue;
            GLuint result = 0xA5A5A5A5;
            bool ok = compute
                ? melonDS::OpenGL::CompileComputeProgram(result, cs, "lifetime compute")
                : melonDS::OpenGL::CompileVertexFragmentProgram(result, vs, fs, "lifetime graphics", {}, {{"color", 0}});
            Check(ok == (failure == 5), "shader helper success/failure result");
            if (ok) { Check(glIsProgram(result), "successful program is live"); glDeleteProgram(result); }
            else Check(result == 0, "failed helper returned a stale program name");
            FailCompileAt = 0; FailLink = FailCreateShader = FailCreateProgram = false;
            CheckReleased("shader helper");
        }
    }
}
}

namespace melonDS
{
// The test reaches private scaler entry points without exposing them as a
// frontend API. It exercises production lazy publication and per-engine scratch.
struct GLRendererLifetimeTestAccess
{
    static GLint ReadTextureLimit(GLRenderer& renderer) { return renderer.MaxTextureSize(); }

    static void CachedSpriteStorage(GLRenderer& renderer)
    {
        auto& a = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        auto& b = static_cast<GLRenderer2D&>(*renderer.Rend2D_B);
        const int queries = TextureLimitQueries;
        const GLint limit = renderer.MaxTextureSize();
        Check(limit > 0 && a.Scratch.EnsureAlphaTextures(256, 192, 2) &&
              b.Scratch.EnsureAlphaTextures(256, 192, 2) &&
              !b.Scratch.EnsureAlphaTextures(limit / 2 + 1, 192, 2) &&
              TextureLimitQueries == queries, "both engines reuse the context texture limit");

        const int checks = FramebufferChecks;
        FailFramebufferCheck = true;
        const bool ready = b.EnsureResolvedOrdinaryOBJNativeLayer();
        FailFramebufferCheck = false;
        Check(!ready && !b.ResolvedOrdinaryOBJNativeLayerFB && !b.ResolvedOrdinaryOBJNativeLayerTex,
              "failed native sprite storage is discarded");
        Check(b.EnsureResolvedOrdinaryOBJNativeLayer() && FramebufferChecks == checks + 2,
              "native sprite storage retries failed validation");
        const auto fb = b.ResolvedOrdinaryOBJNativeLayerFB;
        const auto tex = b.ResolvedOrdinaryOBJNativeLayerTex;
        b.SetScaleFactor(4);
        const int resizedChecks = FramebufferChecks;
        Check(b.EnsureResolvedOrdinaryOBJNativeLayer() && fb && tex &&
              fb == b.ResolvedOrdinaryOBJNativeLayerFB && tex == b.ResolvedOrdinaryOBJNativeLayerTex &&
              FramebufferChecks == resizedChecks, "native sprite storage stays validated across scale changes");
    }

    static void RetryEnhancedCompositor(GLRenderer& renderer)
    {
        auto& a = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        auto& b = static_cast<GLRenderer2D&>(*renderer.Rend2D_B);
        const GLuint standard = a.StandardCompositor.Shader;
        Check(standard && !a.EnhancedCompositor.Shader && a.Compositor == b.Compositor,
              "ordinary startup leaves the enhanced compositor unlinked");
        RendererSettings settings {};
        settings.ScaleFactor = 2;
        settings.WholeScene2D.Enabled = true;
        FailCompileAt = CompileCalls + 2;
        renderer.SetRenderSettings(settings);
        FailCompileAt = 0;
        Check(!a.EnhancedCompositor.Shader && a.Compositor->Shader == standard &&
              a.Compositor == b.Compositor && !a.WholeSceneScaleRequested && !b.WholeSceneScaleRequested,
              "a failed enhanced link preserves both ordinary engines and the previous settings");
        renderer.SetRenderSettings(settings);
        Check(a.EnhancedCompositor.Shader && a.Compositor->Shader == a.EnhancedCompositor.Shader &&
              a.Compositor == b.Compositor && a.WholeSceneScaleRequested && b.WholeSceneScaleRequested,
              "a later settings change can retry the failed link");
    }

    static void CompositorSwitching(GLRenderer& renderer, RendererSettings settings)
    {
        auto& a = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        auto& b = static_cast<GLRenderer2D&>(*renderer.Rend2D_B);
        const GLuint enhanced = a.EnhancedCompositor.Shader;
        Check(enhanced && !a.StandardCompositor.Shader && a.Compositor == b.Compositor,
              "initialize only the requested compositor for both engines");
        settings.WholeScene2D.Enabled = false;
        renderer.SetRenderSettings(settings);
        const GLuint standard = a.StandardCompositor.Shader;
        Check(standard && standard != enhanced && a.Compositor == b.Compositor &&
              a.Compositor->Shader == standard && glGetUniformLocation(standard, "uDirect3DEndpointMode") == -1,
              "ordinary composition excludes enhanced endpoints");
        const int compiled = CompileCalls;
        for (bool active : {true, false, true})
        {
            settings.WholeScene2D.Enabled = active;
            renderer.SetRenderSettings(settings);
            Check(a.Compositor == b.Compositor && a.Compositor->Shader == (active ? enhanced : standard) &&
                  CompileCalls == compiled, "both engines reuse warmed compositor programs without compiling");
        }
    }

    static void FilterHistoryChanges(GLRenderer& renderer)
    {
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        const GLuint textures[] = {engine.NativeTopColorTex, engine.NativeSecondColorTex, engine.NativeMetaTex};
        const std::vector<u32> black(256 * 192);
        for (GLuint tex : textures)
        {
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, black.data());
        }
        auto& history = engine.LayerFilterHistory;
        history.Valid = true;
        engine.FilteredInputsCurrent = true;
        engine.PreserveFilterInputs(0, 192);
        const GLuint current[] = {engine.NativeTopColorTex, engine.NativeSecondColorTex, engine.NativeMetaTex};
        for (GLuint tex : current)
        {
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, black.data());
        }
        auto changed = [&] {
            const GLuint query = engine.CompareFilterInputs(history, history.Settings, current, 3);
            Check(query != 0, "filter history has a comparable frame");
            GLuint samples = 0;
            glGetQueryObjectuiv(query, GL_QUERY_RESULT, &samples);
            return samples != 0;
        };
        Check(!changed(), "identical filter inputs");
        for (GLuint tex : current)
        {
            for (const u8 alpha : {1, 0})
            {
                const u8 pixel[] = {0, 0, 0, alpha};
                glBindTexture(GL_TEXTURE_2D, tex);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 255, 191, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
                Check(changed() == (alpha != 0), "one changed native texel, including metadata alpha");
            }
        }
        auto settings = history.Settings;
        ++settings[0];
        Check(!engine.CompareFilterInputs(history, settings, current, 3), "new filter settings must render");
        engine.FilteredInputsCurrent = true;
        engine.PreserveFilterInputs(1, 192);
        Check(!history.Valid && current[0] == engine.NativeTopColorTex, "partial draw keeps retained rows");
    }

    static void InactiveCaptureEligibility(GLRenderer& renderer)
    {
        for(bool engineB:{false,true})
        {
            auto& engine=static_cast<GLRenderer2D&>(engineB?*renderer.Rend2D_B:*renderer.Rend2D_A);
            auto& gpu=engine.GPU;auto& live=engine.GPU2D;
            const bool screens=gpu.ScreensEnabled,capturing=gpu.CaptureEnable;
            const auto liveDisp=live.DispCnt;const auto liveLayers=live.LayerEnable;const bool liveOBJ=live.OBJEnable;
            const auto mode=engine.WholeSceneScaleMode;const bool captures=engine.WholeSceneScaleCaptureBacked;
            renderer.Reset();gpu.ScreensEnabled=true;gpu.CaptureEnable=false;
            engine.UnitEnabled=true;engine.ForcedBlank=false;engine.DispCnt=live.DispCnt=1u<<16;
            engine.LayerEnable=live.LayerEnable=4;engine.OBJEnable=live.OBJEnable=true;
            engine.WholeSceneScaleMode=RendererSettings::WholeScene2DScaleMode::HighResCompositor;
            engine.WholeSceneScaleCaptureBacked=false;engine.NumSprites=1;engine.SpriteConfig.uOAM[0].Type=4;
            for(auto& bg:engine.LayerConfig.uBGConfig)bg.Type=0;
            engine.LayerConfig.uBGConfig[3].Type=7;
            using Eligibility=GLRenderer2D::WholeSceneScaleEligibility;
            Check(engine.ClassifyWholeSceneScalePath()==Eligibility::Eligible,
                "disabled captured BG/OBJ metadata must not reject the selected scaler");
            live.LayerEnable|=8;
            Check(engine.ClassifyWholeSceneScalePath()==Eligibility::CaptureBackedBG,"newly visible capture BG preserves its guard");
            live.LayerEnable=4;engine.LayerEnable|=8;
            Check(engine.ClassifyWholeSceneScalePath()==Eligibility::CaptureBackedBG,"cached visible capture BG preserves handoff guard");
            engine.LayerEnable=4;live.LayerEnable|=16;
            Check(engine.ClassifyWholeSceneScalePath()==Eligibility::CaptureBackedOBJ,"newly visible capture OBJ preserves its guard");
            live.LayerEnable=4;engine.LayerEnable|=16;
            Check(engine.ClassifyWholeSceneScalePath()==Eligibility::CaptureBackedOBJ,"cached visible capture OBJ preserves its guard");
            engine.LayerEnable=4;live.DispCnt|=0x8000;
            Check(engine.ClassifyWholeSceneScalePath()==Eligibility::CaptureBackedOBJ,"OBJ-window activity remains conservatively guarded");
            live.DispCnt=liveDisp;live.LayerEnable=liveLayers;live.OBJEnable=liveOBJ;
            engine.WholeSceneScaleMode=mode;engine.WholeSceneScaleCaptureBacked=captures;
            gpu.ScreensEnabled=screens;gpu.CaptureEnable=capturing;renderer.Reset();
        }
    }

    static void ZeroStrengthBrightness(GPU& gpu)
    {
        auto& renderer = gpu.GetRenderer();
        RendererSettings settings {};
        settings.ScaleFactor = 2;
        auto& hybrid = settings.WholeScene2D;
        hybrid.Enabled = hybrid.HybridCleanLegacyCandidate = true;
        hybrid.HybridStrictAffineHighRes = hybrid.HybridStrictAffineSourceEnhancement = true;
        hybrid.HybridStrictAffineTopTextBG = true;
        hybrid.Mode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;

        // FFT A2 leaves brightness targets set at EVY=0. Put an ordinary
        // patterned sprite beside a transformed icon, inside its filter margin.
        TestScenes::SetupIndependentPaneSprites(gpu);
        auto& a = gpu.GPU2D_A;
        a.DispCnt = (1u << 16) | (18u << 8) | 16u;
        a.LayerEnable = 18; // text BG1 and OBJ, no 3D
        a.EVY = 0;
        gpu.WriteOAM<u16>(8, 64);
        gpu.WriteOAM<u16>(10, 0x8000 | 64);

        for (auto algorithm : {RendererSettings::GLScaleAlgorithm::NNEDI3,
                               RendererSettings::GLScaleAlgorithm::CuNNy4x32})
        {
            hybrid.Algorithm = algorithm;
            renderer.SetRenderSettings(settings);
            int current = 0, count = 0;
            while (renderer.NeedsShaderCompile()) renderer.ShaderCompileStep(current, count);
            for (u16 mode : {2, 3})
            {
                a.BlendCnt = (mode << 6) | 0x3F;
                renderer.Start3DRendering();
                for (int y = 0; y < 192; ++y)
                {
                    gpu.VCount = y;
                    renderer.DrawSprites(y);
                    renderer.DrawScanline(y);
                }
                renderer.VBlank();
                renderer.SwapBuffers();
                int w, h;
                std::vector<u32> pixels;
                Check(renderer.ReadWholeScene2DDebugView(0, WholeScene2DDebugView::FinalTop, w, h, pixels)
                      && w == 512 && h == 384 && pixels.size() == 512*384, "brightness test output");
                renderer.VBlankEnd();

                // A native sprite repeats each texel across both output columns.
                bool filtered = false;
                for (int y = 66; y < 94; ++y)
                    for (int x = 65; x < 71; ++x)
                    {
                        const int i = (2*y)*w + 2*x;
                        filtered |= pixels[i] != pixels[i+1];
                    }
                Check(filtered, "zero-strength brightness must preserve ordinary sprite filtering");
            }
        }
    }

    static void WindowBatching(GPU& gpu)
    {
        auto& renderer = static_cast<GLRenderer&>(gpu.GetRenderer());
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        RendererSettings settings {};
        settings.ScaleFactor = 2;
        settings.VulkanFinalNativeUpscale = settings.VulkanFinal3DResolve = true;
        auto& hybrid = settings.WholeScene2D;
        hybrid.Enabled = hybrid.HybridCleanLegacyCandidate = true;
        hybrid.HybridStrictAffineHighRes = hybrid.HybridStrictAffineSourceEnhancement = true;
        hybrid.Mode = settings.VulkanSceneMode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        hybrid.Algorithm = settings.VulkanFinalUpscaleAlgorithm = RendererSettings::GLScaleAlgorithm::Spline36;
        hybrid.HybridAffineAlpha = RendererSettings::AffineAlphaReconstruction::Bilinear;
        hybrid.HybridAffineSampling = RendererSettings::AffineSampling::OutputGrid;
        renderer.SetRenderSettings(settings);
        int current = 0, count = 0;
        while (renderer.NeedsShaderCompile()) renderer.ShaderCompileStep(current, count);

        TestScenes::SetupIndependentPaneSprites(gpu);
        gpu.WriteOAM<u16>(8, 0x100 | 64);
        gpu.WriteOAM<u16>(10, 0x8000 | 128);
        Vertex vertices[3] {};
        Polygon triangle {};
        TestScenes::SetTriangle(gpu.GPU3D, triangle, vertices);
        auto& a = gpu.GPU2D_A;
        auto draw = [&](int start, int end, u32 window, bool priorityChange = false) {
            renderer.Start3DRendering();
            for (int y = 0; y < 192; ++y)
            {
                gpu.VCount = y;
                const bool active = y >= start && y < end;
                a.DispCnt = (a.DispCnt & ~0x6000u) | (active ? window : 0u);
                a.BGCnt[1] = active && priorityChange ? 0x1002 : 0x1001;
                renderer.DrawSprites(y);
                renderer.DrawScanline(y);
            }
            renderer.VBlank();
            renderer.SwapBuffers();
            int w, h;
            std::vector<u32> pixels;
            Check(renderer.ReadWholeScene2DDebugView(0, WholeScene2DDebugView::FinalTop, w, h, pixels)
                  && w == 512 && h == 384 && pixels.size() == 512*384, "window batch output");
            renderer.VBlankEnd();
            return pixels;
        };
        draw(0, 0, 0);
        const auto intact = draw(0, 0, 0);
        // WINOUT hides every layer for the band. Preserve that change and
        // both enhanced icons, even if the window ends at the first OBJ row.
        a.WinCnt[2] = 0;
        for (int start : {44, 120})
        {
            const auto image = draw(start, start+4, start == 44 ? 0x2000 : 0x4000);
            Check(image[(start+2)*2*512+256] != intact[(start+2)*2*512+256] || start == 44,
                  "batched window still masks the panel");
            Check(std::equal(intact.begin()+64*2*512, intact.begin()+96*2*512,
                             image.begin()+64*2*512), "distant WIN0/1 preserves both icons");
        }
        a.WinCnt[2] = 63;
        Check(draw(60, 64, 0x2000) == intact, "pass-through window preserves the full frame");
        a.WinCnt[2] = 0;
        draw(60, 68, 0x2000);
        Check(!engine.WindowBatchLimit, "window reaching the first OBJ row closes the batch");
        draw(80, 84, 0x4000);
        Check(!engine.WindowBatchLimit, "intersecting window keeps the split");
        draw(120, 124, 0x2000, true);
        Check(!engine.WindowBatchLimit, "simultaneous priority change keeps the split");
        Check(draw(0, 0, 0) == intact, "window state resets after fallback");
    }

    static void StrictAffineRowEpochReuse(GLRenderer& renderer)
    {
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        QScopedValueRollback<WholeSceneOutputPlan> restore(engine.WholeScenePlan);
        auto& plan = engine.WholeScenePlan;
        plan.Valid = true;
        plan.SelectedPath = WholeSceneRenderPath::StrictAffineHighRes;
        auto& product = plan.SelectedRepresentationProduct;
        product.Valid = true;
        product.ValidYStart = 32;
        product.ValidYEnd = 96;

        // A distinct sentinel makes a redundant rehash observable.
        const u64 fresh = engine.BuildWholeSceneRowEpochIdentity(32, 96);
        product.RowEpochIdentity = fresh == 1 ? 2 : 1;
        Check(engine.BuildStrictAffineSemanticRecipeIntent(32, 96).RowEpochIdentity ==
                  product.RowEpochIdentity, "reuse matching strict plan rows");
        Check(engine.BuildStrictAffineSemanticRecipeIntent(32, 96, false, true).RowEpochIdentity ==
                  fresh, "strict override hashes its own rows");
        Check(engine.StrictAffinePlanRowEpochIdentity(0, 96) ==
                  engine.BuildWholeSceneRowEpochIdentity(0, 96) &&
              engine.StrictAffinePlanRowEpochIdentity(32, 192) ==
                  engine.BuildWholeSceneRowEpochIdentity(32, 192),
              "expanded range must not borrow a partial row identity");

        product.Valid = false;
        Check(engine.StrictAffinePlanRowEpochIdentity(32, 96) == fresh, "invalid product rehash");
        product.Valid = true;
        product.RowEpochIdentity = 0;
        Check(engine.StrictAffinePlanRowEpochIdentity(32, 96) == fresh, "missing row identity rehash");
    }

    static void DeferredPromotionRollback(GLRenderer& renderer)
    {
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_B);
        renderer.Reset();
        const bool oldEnhancement = engine.WholeSceneScaleHybridStrictAffineSourceEnhancement;
        engine.WholeSceneScaleHybridStrictAffineSourceEnhancement = false;
        engine.NumSprites = 0;
        const GLfloat red[] = {1, 0, 0, 1};
        glBindFramebuffer(GL_FRAMEBUFFER, engine.OutputFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearBufferfv(GL_COLOR, 0, red);

        using Failure = DeferredStrictAffinePromotionFailure;
        const auto previousPath = WholeSceneRenderPath::FinalNativeUpscale;
        engine.RecordWholeScenePresentation(previousPath, 0, 192, false, false, false, 0);
        engine.PreparedPresentation.NativeExactFinalValid = true;
        engine.WholeScenePlan.Valid = true;
        engine.WholeScenePlan.SelectedPath = previousPath;
        engine.WholeSceneTrace.DeferredScanlineStrictAffineEligible = true;
        engine.WholeSceneRecipePreparation.Compositor.Evaluated = true;
        engine.WholeSceneExecutionTrace.ObservedTransformMask = 9;
        engine.StrictAffineOrderedAssessment.Assessed = true;
        engine.StrictAffineVisibleBGMask = 1u << 3;
        engine.StrictAffineTransformedBGMask = 1u << 2;
        engine.StrictAffineIdentityEquivalentBGMask = 1u << 3;
        engine.StrictAffineHighResolutionGeometryRequired = false;
        engine.SemanticAffineOBJRoles.IdentityGrace[7] = 3;
        engine.SemanticAffineOBJRoles.Mask[0] = 1u << 7;
        engine.OrdinaryOBJBandProductsValid = true;
        engine.OrdinaryOBJBandProducts.Bands.emplace_back();
        engine.OrdinaryOBJOperandPlanHash = 29;
        engine.WholeSceneDebugProducts.OverlayScaled = true;

        for (const auto failure : {Failure::ResolvedOrdinaryOBJ, Failure::HistoricalSources})
        {
            GLRenderer2D::DeferredScanlineStrictAffinePlan deferred{};
            deferred.RequiresResolvedOrdinaryOBJ = failure == Failure::ResolvedOrdinaryOBJ;
            deferred.Assessment.HistoricalSourceUsed = failure == Failure::HistoricalSources;
            // The missing historical epoch fails after the candidate resets
            // the trace and advances affine OBJ continuity.
            deferred.Assessment.HistoricalSourceEpochCount = 1;
            deferred.AffineBGMask = 1u << 2;
            deferred.HasAffineOBJ = true;
            WholeSceneOutputPlan candidate{};
            candidate.Valid = true;
            candidate.SelectedPath = WholeSceneRenderPath::StrictAffineHighRes;
            engine.PromoteDeferredScanlineStrictAffine(candidate, deferred);

            Check(engine.WholeSceneTrace.DeferredPromotionFailure == failure &&
                  engine.WholeSceneTrace.DeferredScanlineStrictAffineEligible,
                  "deferred rejection is recorded separately from eligibility");
            Check(engine.WholeScenePlan.Valid && engine.WholeScenePlan.SelectedPath == previousPath &&
                  engine.PreparedPresentation.Path == previousPath &&
                  engine.PreparedPresentation.YStart == 0 && engine.PreparedPresentation.YEnd == 192 &&
                  engine.PreparedPresentation.NativeExactFinalValid &&
                  engine.NativeProducts.State().LastPath == previousPath &&
                  engine.NativeProducts.State().EpochValid,
                  "failed deferred promotion keeps the presented plan and frame ledger");
            Check(engine.WholeSceneRecipePreparation.Compositor.Evaluated &&
                  engine.WholeSceneExecutionTrace.ObservedTransformMask == 9 &&
                  engine.StrictAffineOrderedAssessment.Assessed &&
                  engine.WholeSceneDebugProducts.OverlayScaled &&
                  engine.OrdinaryOBJBandProductsValid &&
                  engine.OrdinaryOBJBandProducts.Bands.size() == 1 &&
                  engine.OrdinaryOBJOperandPlanHash == 29,
                  "failed deferred promotion restores recipes and prepared product state");
            Check(engine.StrictAffineVisibleBGMask == (1u << 3) &&
                  engine.StrictAffineTransformedBGMask == (1u << 2) &&
                  engine.StrictAffineIdentityEquivalentBGMask == (1u << 3) &&
                  !engine.StrictAffineHasAffineOBJ &&
                  !engine.StrictAffineHighResolutionGeometryRequired &&
                  engine.SemanticAffineOBJRoles.IdentityGrace[7] == 3 &&
                  engine.SemanticAffineOBJRoles.Mask[0] == (1u << 7),
                  "failed deferred promotion preserves affine demand and role continuity");
            glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.OutputFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            std::vector<u8> pixels(engine.ScreenW * engine.ScreenH * 4);
            glReadPixels(0, 0, engine.ScreenW, engine.ScreenH, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            for (size_t i = 0; i < pixels.size(); i += 4)
                Check(pixels[i] == 255 && pixels[i + 1] == 0 && pixels[i + 2] == 0 && pixels[i + 3] == 255,
                      "failed deferred promotion preserves presented pixels");
        }

        engine.WholeSceneScaleHybridStrictAffineSourceEnhancement = oldEnhancement;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        renderer.Reset();
        Check(glGetError() == GL_NO_ERROR, "deferred promotion rollback GL state");
    }

    static void FirstScanlineEligibility(GLRenderer& renderer)
    {
        using Eligibility = WholeSceneScaleEligibility;
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        auto& regs = engine.GPU2D;
        for (bool initiallyBlank : {false, true})
        {
            renderer.Reset();
            engine.GPU.ScreensEnabled = regs.Enabled = true;
            engine.GPU.CaptureEnable = false;
            regs.DispCnt = 1u << 16;
            regs.LayerEnable = 0;
            regs.OBJEnable = false;
            regs.ForcedBlank = initiallyBlank;
            engine.DrawSprites(0);
            engine.DrawScanline(0);
            const auto& frame = engine.NativeProducts.State();
            const auto first = initiallyBlank ? Eligibility::ScreenUnavailable : Eligibility::Eligible;
            Check(frame.EpochValid && frame.FrameEligibility == first,
                  "first row owns the initial eligibility after reset");

            regs.ForcedBlank = !initiallyBlank;
            for (int y : {1, 2})
            {
                engine.DrawSprites(y);
                engine.DrawScanline(y);
            }
            Check(frame.FrameEligibility == first && frame.LastEligibility != first &&
                  (frame.EpochInvalidReason & WholeSceneNativeProductEpochInvalidEligibility) != 0 &&
                  !engine.NativeProducts.CanFinalize(), "a real blanking transition invalidates the frame");
        }
        regs.ForcedBlank = false;
        renderer.Reset();
    }

    using AffineInputs = std::array<std::vector<u32>, 2>;
    static void AffineScanlineStepReference(GLRenderer& renderer, AffineInputs& standard)
    {
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_B);
        auto& gpu = engine.GPU;
        auto& regs = engine.GPU2D;
        const auto savedMode = engine.WholeSceneScaleMode;
        const bool savedRotation = engine.WholeSceneScaleHybridStrictAffineHighRes;
        const u32 savedVCount = gpu.VCount;
        renderer.Reset();
        engine.SetWholeSceneScaleMode(RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale);
        engine.SetWholeSceneScaleHybridStrictAffineHighRes(true);
        gpu.ScreensEnabled = regs.Enabled = true;
        gpu.CaptureEnable = false;
        regs.ForcedBlank = false;
        regs.DispCnt = (1u << 16) | (1u << 11) | 1u;
        regs.LayerEnable = 1u << 3;
        regs.OBJEnable = false;
        regs.BlendCnt = 0;
        regs.BGCnt[3] = (1u << 13) | 4u;
        regs.BGRotA[1] = 256;
        regs.BGRotB[1] = regs.BGRotC[1] = 0;
        gpu.MapVRAM_CD(2, 0x84);
        gpu.WritePalette<u16>(0x402, 0x001F);
        gpu.WritePalette<u16>(0x404, 0x7C00);
        for (u32 i = 0; i < 256; ++i)
            gpu.WriteVRAM_BBG<u8>(i, 0);
        for (u32 i = 0; i < 64; ++i)
            gpu.WriteVRAM_BBG<u8>(0x4000 + i, 1 + ((i >> 3) & 1));

        const auto render = [&](s16 registerStep, bool useObservedStep) {
            regs.BGRotD[1] = registerStep;
            regs.BGXRefInternal[1] = 0;
            for (u32 y = 0; y < 192; ++y)
            {
                gpu.VCount = y;
                regs.BGYRefInternal[1] = y * 128;
                engine.DrawSprites(y);
                engine.DrawScanline(y);
            }
            engine.VBlank();
            const auto& observed = engine.ScanlineConfig.uScanline[0].BGOffset[3];
            Check((observed[2] != 0) == (registerStep != 128), "record a changing affine scanline step");
            if (!useObservedStep)
                for (auto& row : engine.ScanlineConfig.uScanline)
                    row.BGOffset[3][2] = row.BGOffset[3][3] = 0;

            // Exclude the last row, where neither renderer has lookahead.
            engine.RenderCompositorPass(engine.OutputFB, engine.OBJLayerTex,
                engine.ScreenW, engine.ScreenH, 0, 191, engine.ScaleFactor,
                1, false, false, false, 0, 0, false, false, 0, 0,
                true, 0, false, false, true);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.OutputFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            std::vector<u8> pixels(engine.ScreenW * 191 * engine.ScaleFactor * 4);
            glReadPixels(0, 0, engine.ScreenW, 191 * engine.ScaleFactor, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };

        const auto reference = render(128, true);
        Check(reference == render(256, true), "affine presentation follows latched rows despite the guest PD register");
        // Keep the draw and the latched-row check above. On Ubuntu ARM64
        // llvmpipe the expanded-view negative control can produce identical pixels.
        const bool distinct = reference != render(256, false);
        const char* driver = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
        if (WideMelon::Enabled() && qEnvironmentVariableIntValue("MELONDS_TEST_SKIP_WIDE_AFFINE_CONTROL") == 1 &&
            driver && std::strstr(driver, "llvmpipe"))
            std::printf("[GL lifetime] SKIP expanded affine negative control on llvmpipe (distinct=%d)\n", int(distinct));
        else
            Check(distinct, "affine scanline fixture exposes vertical sampling differences");

        regs.DispCnt |= 3u << 13;
        regs.Win1Coords[0] = 32;
        regs.Win1Coords[1] = 224;
        regs.Win0Coords[0] = 104;
        regs.Win0Coords[1] = 152;
        regs.WinCnt[0] = regs.WinCnt[2] = 0;
        regs.WinCnt[1] = 0x28;
        regs.BGRotD[1] = 256;
        const auto drawWindowed = [&] {
            for (u32 y = 0; y < 192; ++y)
            {
                gpu.VCount = y;
                regs.Win1Active = y >= 32 && y < 160;
                regs.Win0Active = y >= 64 && y < 128;
                regs.BGYRefInternal[1] = y * 128 + 64;
                engine.DrawSprites(y);
                engine.DrawScanline(y);
            }
            engine.VBlank();
        };
        const auto readFilterInput = [&](bool filter) {
            engine.RenderNativeExactFinal(0, 192, false, 0, 0, filter);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.NativeExactFinalFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            std::vector<u32> pixels(256 * 192);
            glReadPixels(0, 0, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        drawWindowed();
        const auto& row = engine.ScanlineConfig.uScanline;
        Check(row[31].BGOffset[3][2] == 0 && (u32(row[32].BGOffset[3][2]) >> 30u) == 3u &&
              row[63].BGOffset[3][2] == 0 && row[159].BGOffset[3][2] == 0,
              "windowed affine sampling tags stable pairs and skips window transitions");
        const auto exact = readFilterInput(false);
        const auto filtered = readFilterInput(true);
        Check(exact != filtered && exact == readFilterInput(false),
              "windowed affine taps apply only to the selected filter input");
        if (!WideMelon::Enabled())
            standard = {exact, filtered};
        else
            Check(standard[0] == exact && standard[1] == filtered,
                  "expanded margins preserve both native and filtered windowed affine inputs");
        bool maskedPixelsExact = true;
        for (u32 y = 0; y < 192; ++y) for (u32 x = 0; x < 256; ++x)
            if (x < 32 || x >= 224 || y < 32 || y >= 160 ||
                (x >= 104 && x < 152 && y >= 64 && y < 128))
                maskedPixelsExact &= exact[y*256+x] == filtered[y*256+x];
        Check(maskedPixelsExact, "both rectangular windows retain native layer ownership");

        regs.BlendCnt = 0xc8;
        regs.EVY = 8;
        drawWindowed();
        const auto effect = readFilterInput(false);
        const auto filteredEffect = readFilterInput(true);
        auto expectEffect = [](u32 pixel) {
            const u32 color = ColorBrightnessDown(pixel >> 2, 8, 7);
            return (pixel & 0xff000000u) | ((color & 0x003f3f3fu) << 2);
        };
        Check(effect != filteredEffect, "windowed affine taps affect the darkened background");
        for (u32 y = 0; y < 192; ++y) for (u32 x = 0; x < 256; ++x)
        {
            const bool darken = x >= 32 && x < 224 && y >= 32 && y < 160 &&
                !(x >= 104 && x < 152 && y >= 64 && y < 128);
            const auto i = y*256+x;
            Check(effect[i] == (darken ? expectEffect(exact[i]) : exact[i]) &&
                  filteredEffect[i] == (darken ? expectEffect(filtered[i]) : filtered[i]),
                  "windowed affine taps preserve the native brightness equation and effect permissions");
        }

        using Fragmentation = RendererSettings::WholeScene2DFragmentationFallback;
        const auto savedFragmentation = engine.WholeSceneScaleFragmentationFallback;
        const auto savedAlgorithm = engine.WholeSceneScaleAlgorithm;
        const bool savedScaleRequested = engine.WholeSceneScaleRequested;
        engine.SetWholeSceneScaleRequested(true);
        engine.SetWholeSceneScaleAlgorithm(RendererSettings::GLScaleAlgorithm::Spline36);
        const auto blendTimeline = [&](Fragmentation policy, bool alpha = false, bool paired = false) {
            engine.SetWholeSceneScaleFragmentationFallback(policy);
            engine.ResetWholeSceneUpdateTiming();
            gpu.WritePalette<u16>(0x402, 0x001F);
            if (alpha) gpu.WritePalette<u16>(0x400, 0);
            for (u32 y = 0; y < 192; ++y)
            {
                gpu.VCount = y;
                regs.Win1Active = y >= 32 && y < 160;
                regs.Win0Active = y >= 64 && y < 128;
                regs.BGYRefInternal[1] = y * 128 + 64;
                if (alpha)
                {
                    regs.BlendCnt = y < 76 ? 0x2048 : 0x2148;
                    regs.EVA = y < 44 ? 12 : 5;
                    regs.EVB = y < 128 ? 4 : 11;
                    regs.EVY = 0;
                }
                else
                {
                    regs.BlendCnt = y < 76 ? 0xc8 : 0x88;
                    regs.EVY = y < 44 ? 0 : y < 128 ? 6 : 10;
                }
                if (y == 100)
                {
                    if (paired)
                        gpu.WritePalette<u32>(0x400, 0x03E07C00);
                    else
                    {
                        if (alpha) gpu.WritePalette<u16>(0x400, 0x7C00);
                        gpu.WritePalette<u16>(0x402, 0x03E0);
                    }
                }
                engine.DrawSprites(y);
                engine.DrawScanline(y);
            }
            engine.VBlank();
            glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.OutputFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            std::vector<u32> pixels(engine.ScreenW * engine.ScreenH);
            glReadPixels(0, 0, engine.ScreenW, engine.ScreenH, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        const auto split = blendTimeline(Fragmentation::CurrentForSevere);
        const auto splitCount = engine.WholeSceneCurrentUpdateDebugTrace.PartialCompositeRangeCount;
        const auto batched = blendTimeline(Fragmentation::Off);
        const auto& trace = engine.WholeSceneCurrentUpdateDebugTrace;
        Check(engine.WholeSceneBatchedBlend && splitCount > trace.PartialCompositeRangeCount,
              "blend-only changes avoid split compositor draws");
        Check(std::find(std::begin(trace.PartialCompositeEnd), std::end(trace.PartialCompositeEnd), 100) !=
              std::end(trace.PartialCompositeEnd), "a palette change still flushes the pending blend rows");
        Check(split == batched, "batching preserves the split image across window, blend and palette changes");

        // No windows. Blend weights alone can stay in the scanline UBO.
        // The target change and a word updating backdrop + ink must split.
        const auto savedDisplay = regs.DispCnt;
        const auto savedEVA = regs.EVA, savedEVB = regs.EVB;
        regs.DispCnt &= ~(3u << 13);
        const auto alphaSplit = blendTimeline(Fragmentation::CurrentForSevere, true);
        const auto alphaBatch = blendTimeline(Fragmentation::Off, true, true);
        Check(!trace.PartialCompositeRangeOverflow, "alpha boundary trace fits the recorded ranges");
        const auto boundary = [&](int line) {
            const auto end = std::begin(trace.PartialCompositeEnd) + trace.PartialCompositeRangeCount;
            return std::find(std::begin(trace.PartialCompositeEnd), end, line) != end;
        };
        Check(engine.WholeSceneBatchedBlend && !boundary(44) && !boundary(128),
              "unwindowed alpha coefficients batch without splitting");
        Check(boundary(76) && boundary(100), "alpha target and paired palette writes flush pending rows");
        Check(alphaBatch == alphaSplit, "batched alpha and paired writes match split draws and halfword writes");
        regs.DispCnt = savedDisplay;
        regs.EVA = savedEVA;
        regs.EVB = savedEVB;
        gpu.WritePalette<u16>(0x400, 0);
        regs.BlendCnt = 0;
        regs.BGXRefInternal[1] = 96;
        regs.BGRotD[1] = 0;
        gpu.WritePalette<u16>(0x402, 0x001F);
        for (u32 i = 0; i < 64; ++i)
            gpu.WriteVRAM_BBG<u8>(0x4000 + i, WindowedAffineEdge::TileRows[i % 16]);
        drawWindowed();
        const auto edgeExact = readFilterInput(false);
        Check(WindowedAffineEdge::Check(edgeExact, readFilterInput(true)),
              "windowed affine taps normalize visible colours and preserve native holes");

        engine.SetWholeSceneScaleRequested(savedScaleRequested);
        engine.SetWholeSceneScaleAlgorithm(savedAlgorithm);
        engine.SetWholeSceneScaleFragmentationFallback(savedFragmentation);
        engine.SetWholeSceneScaleMode(savedMode);
        engine.SetWholeSceneScaleHybridStrictAffineHighRes(savedRotation);
        gpu.VCount = savedVCount;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        renderer.Reset();
        Check(glGetError() == GL_NO_ERROR, "affine scanline fixture GL state");
    }

    static void FragmentationReference(GLRenderer& renderer)
    {
        using Policy = RendererSettings::WholeScene2DFragmentationFallback;
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        auto& gpu = engine.GPU;
        auto& regs = engine.GPU2D;
        const auto savedMode = engine.WholeSceneScaleMode;
        const auto savedPolicy = engine.WholeSceneScaleFragmentationFallback;
        const auto savedRequested = engine.WholeSceneScaleRequested;
        for (const auto policy : {Policy::Off, Policy::AutoCurrentForBitmap, Policy::FinalNative, Policy::CurrentForSevere})
        {
            renderer.Reset();
            engine.SetWholeSceneScaleMode(RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale);
            engine.SetWholeSceneScaleFragmentationFallback(policy);
            engine.WholeSceneScaleRequested = true;
            gpu.ScreensEnabled = regs.Enabled = true;
            gpu.CaptureEnable = false;
            gpu.MasterBrightnessA = regs.ForcedBlank = 0;
            regs.DispCnt = (1u << 16) | 0x405;
            regs.LayerEnable = 4;
            regs.OBJEnable = false;
            regs.BlendCnt = 0;
            regs.BGCnt[2] = (1 << 14) | (1 << 7) | 4;
            regs.BGRotA[0] = regs.BGRotD[0] = 256;
            regs.BGRotB[0] = regs.BGRotC[0] = 0;
            int firstFinal = -1, firstCurrent = -1;
            for (int y = 0; y < 72; ++y)
            {
                regs.EVY = y & 1;
                regs.BGXRefInternal[0] = 0;
                regs.BGYRefInternal[0] = y * 256;
                engine.DrawSprites(y);
                engine.DrawScanline(y);
                if (firstFinal < 0 && engine.WholeSceneHybridFragmentationGuardTripped) firstFinal = y;
                if (firstCurrent < 0 && engine.WholeSceneCurrentFragmentationGuardTripped) firstCurrent = y;
            }
            std::printf("Compute bitmap slowdown policy %d first final/current boundary %d/%d\n",int(policy),firstFinal,firstCurrent);
            engine.VBlank();
            const int wantFinal = policy==Policy::FinalNative || policy==Policy::CurrentForSevere ? 8 : -1;
            const int wantCurrent = policy==Policy::AutoCurrentForBitmap ? 8 : policy==Policy::CurrentForSevere ? 64 : -1;
            if (firstFinal != wantFinal || firstCurrent != wantCurrent)
                throw std::runtime_error("Compute bitmap fragmentation thresholds changed");
        }
        renderer.Reset();
        engine.SetWholeSceneScaleMode(savedMode);
        engine.SetWholeSceneScaleFragmentationFallback(savedPolicy);
        engine.WholeSceneScaleRequested = savedRequested;
    }

    static void BitmapRowReference(GLRenderer& renderer, bool engineB)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        auto& gpu = engine.GPU;
        auto& regs = engine.GPU2D;
        const auto oldMode = engine.WholeSceneScaleMode;
        const auto oldAlgorithm = engine.WholeSceneScaleAlgorithm;
        const bool oldRequested = engine.WholeSceneScaleRequested;
        const bool oldPhysical = renderer.PhysicalFinalUpscale;
        const u32 bank = engineB ? 2 : 0;
        auto* mapping = engineB ? gpu.VRAMMap_BBG : gpu.VRAMMap_ABG;
        const size_t mappingCount = engineB ? std::size(gpu.VRAMMap_BBG) : std::size(gpu.VRAMMap_ABG);
        std::vector<u32> savedMapping(mapping, mapping + mappingCount);
        std::fill(mapping, mapping + mappingCount, 1u << bank);
        std::vector<u16> image(256 * 192);
        for (int y = 0; y < 192; ++y)
            for (int x = 0; x < 256; ++x)
                image[y * 256 + x] = 0x8000 | ((x ^ y) & 31) |
                    (((x / 3 + y) & 31) << 5) | (((x + y / 7) & 31) << 10);
        // A stationary text overlay with alternating opaque/transparent pixels.
        // Its map shares VRAM with the bitmap but lies outside the streamed row.
        std::fill(image.begin() + 16384, image.begin() + 17408, 0x8000);
        const auto render = [&](bool stream, int mode, RendererSettings::GLScaleAlgorithm algorithm) {
            renderer.Reset();
            engine.SetWholeSceneScaleMode(static_cast<RendererSettings::WholeScene2DScaleMode>(std::max(mode, 0)));
            engine.SetWholeSceneScaleAlgorithm(algorithm);
            engine.WholeSceneScaleRequested = mode >= 0;
            renderer.PhysicalFinalUpscale = mode == 2;
            gpu.ScreensEnabled = true;
            gpu.CaptureEnable = false;
            gpu.MasterBrightnessA = gpu.MasterBrightnessB = 0;
            gpu.PaletteDirty = 0xF;
            regs.Enabled = true;
            regs.ForcedBlank = 0;
            regs.DispCnt = (1u << 16) | (1u << 10) | (1u << 8) | 5;
            regs.LayerEnable = (1u << 2) | 1;
            regs.OBJEnable = false;
            regs.BlendCnt = 0;
            regs.BGCnt[0] = (6u << 2) | (16u << 8);
            regs.BGXPos[0] = regs.BGYPos[0] = 0;
            regs.BGCnt[2] = (1u << 7) | (1u << 2) | (1u << 14);
            regs.BGRotA[0] = 256;
            regs.BGRotB[0] = regs.BGRotC[0] = 0;
            regs.BGRotD[0] = stream ? 1 : 256;
            std::memcpy(gpu.VRAM[bank], image.data(), image.size() * sizeof(u16));
            std::memset(gpu.VRAM[bank] + 98304, 0x01, 32);
            reinterpret_cast<u16*>(gpu.Palette)[(engineB ? 512 : 0) + 129] = 31;
            gpu.VRAMDirty[bank] = NonStupidBitField<256>(0, 256);
            for (int y = 0; y < 192; ++y)
            {
                if (stream)
                {
                    std::memcpy(gpu.VRAM[bank], image.data() + y * 256, 512);
                    gpu.VRAMDirty[bank][0] = true;
                }
                regs.BGXRefInternal[0] = 0;
                regs.BGYRefInternal[0] = stream ? y : y * 256;
                // A new master brightness on the other engine can request
                // a parent update at row zero, before any rows are pending.
                renderer.NeedPartialRender = engineB && stream && y == 0;
                engine.DrawSprites(y);
                engine.DrawScanline(y);
            }
            engine.VBlank();
            if (stream && !engine.BitmapRowDeferred)
                throw std::runtime_error("row stream not staged: engine " + std::to_string(engineB) +
                    " mode " + std::to_string(mode) + " type " + std::to_string(engine.LayerConfig.uBGConfig[2].Type) +
                    " source " + std::to_string(engine.BitmapRowSource(2, 0)) +
                    " path " + std::to_string(static_cast<int>(engine.PreparedPresentation.Path)));
            glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.OutputFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            std::vector<u8> pixels(engine.ScreenW * engine.ScreenH * 4);
            glReadPixels(0, 0, engine.ScreenW, engine.ScreenH, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        for (int mode = -1; mode < 5; ++mode)
            for (const auto algorithm : {RendererSettings::GLScaleAlgorithm::Spline36,
                                        RendererSettings::GLScaleAlgorithm::ArtCNNDN,
                                        RendererSettings::GLScaleAlgorithm::XBRZ,
                                        RendererSettings::GLScaleAlgorithm::ArtCNN,
                                        RendererSettings::GLScaleAlgorithm::NNEDI3,
                                        RendererSettings::GLScaleAlgorithm::CuNNy4x32})
            {
                // Source-space Spline36 requires neighbouring original rows:
                // its ordinary fallback cannot equal a contiguous bitmap.
                if (mode == 1 && algorithm == RendererSettings::GLScaleAlgorithm::Spline36) continue;
                const auto reference = render(false, mode, algorithm);
                const auto staged = render(true, mode, algorithm);
                if (reference != staged)
                    throw std::runtime_error("bitmap row reference differs: engine " + std::to_string(engineB) +
                        " mode " + std::to_string(mode) + " algorithm " + std::to_string(static_cast<int>(algorithm)));
            }
        const int oldScale = renderer.ScaleFactor;
        renderer.SetScaleFactor(1);
        const auto nativeReference = render(false, -1, RendererSettings::GLScaleAlgorithm::Spline36);
        Check(nativeReference == render(true, -1, RendererSettings::GLScaleAlgorithm::Spline36),
              "native resolution row staging preserves exact pixels");
        renderer.SetScaleFactor(oldScale);
        // An owned capture must keep its high-resolution detail without
        // enhancing native 2D text, or changing canonical native products.
        for (int mode : {-1, 2})
        {
            const auto ordinary = render(true, mode, RendererSettings::GLScaleAlgorithm::Spline36);
            std::vector<u8> source(engine.ScreenW * engine.ScreenH * 4);
            for (int y = 0; y < engine.ScreenH; ++y)
                for (int x = 0; x < engine.ScreenW; ++x)
                {
                    auto* pixel = source.data() + (y * engine.ScreenW + x) * 4;
                    pixel[0] = 0;pixel[1] = (x & 1) ? 255 : 0;pixel[2] = (x & 1) ? 0 : 255;pixel[3] = 255;
                }
            glBindTexture(GL_TEXTURE_2D, renderer.HighResDisplayCaptureFullTex[0]);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,engine.ScreenW,engine.ScreenH,GL_RGBA,GL_UNSIGNED_BYTE,source.data());
            const auto slot = renderer.CopiedCaptures.Store(0x18000,reinterpret_cast<const u8*>(image.data()));
            Check(renderer.RetainCopiedCaptureProduct(slot,0), "retain capture for presentation-domain test");
            engine.CopiedBitmapProof = {};
            for (u32 y = 0; y < 192; ++y)
                engine.CopiedBitmapProof.Observe(y, CaptureCopyTracker::Row{slot,renderer.CopiedCaptures.Get(slot).Generation,y});
            engine.CopiedBitmapLayer = 2;
            engine.CopiedBitmapPresentation = engine.CopiedBitmapPresentationState();
            std::copy(std::begin(engine.BGLayerArtworkGeneration),std::end(engine.BGLayerArtworkGeneration),engine.CopiedBitmapOtherSources);
            const auto readNative = [&] {
                glBindFramebuffer(GL_READ_FRAMEBUFFER,engine.NativeOutputFB);glReadBuffer(GL_COLOR_ATTACHMENT0);
                std::vector<u8> pixels(256*192*4);
                glReadPixels(0,0,256,192,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());return pixels;
            };
            const auto canonical = readNative();
            Check(engine.RenderCopiedCaptureOverlay(), "copied bitmap can use the selected presentation domain");
            Check(readNative()==canonical, "copied presentation never overwrites canonical native pixels");
            Check(engine.CopiedBitmapNativePresentationValid == (mode == 2), "physical postprocessing alone uses private native input");
            if (mode == -1)
            {
                glBindFramebuffer(GL_READ_FRAMEBUFFER,engine.OutputFB);glReadBuffer(GL_COLOR_ATTACHMENT0);
                std::vector<u8> actual(source.size());
                glReadPixels(0,0,engine.ScreenW,engine.ScreenH,GL_RGBA,GL_UNSIGNED_BYTE,actual.data());
                for (int y = 0; y < engine.ScreenH; ++y)
                    for (int x = 0; x < engine.ScreenW; ++x)
                    {
                        const auto offset = (y * engine.ScreenW + x) * 4;
                        const auto* expected = ((x / oldScale) & 1) ? source.data() : ordinary.data();
                        Check(std::memcmp(actual.data()+offset,expected+offset,4)==0,
                              "scaling off keeps native text pixels over high-resolution capture pixels");
                    }
            }
        }
        std::copy(savedMapping.begin(), savedMapping.end(), mapping);
        engine.SetWholeSceneScaleMode(oldMode);
        engine.SetWholeSceneScaleAlgorithm(oldAlgorithm);
        engine.WholeSceneScaleRequested = oldRequested;
        renderer.PhysicalFinalUpscale = oldPhysical;
        renderer.Reset();
        Check(glGetError() == GL_NO_ERROR, "bitmap row reference GL state");
        std::puts("[GL lifetime] streamed rows match complete bitmap across compositors and scalers");
    }

    static void PostprocessingNativeArtwork(GLRenderer& renderer, bool engineB)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        const auto mode = engine.WholeSceneScaleMode;
        const bool requested = engine.WholeSceneScaleRequested;
        const bool affine = engine.WholeSceneScaleHybridStrictAffineHighRes;
        renderer.Reset();
        engine.UpdateLayerConfig(); // Select the native BG backing textures, as a real scanline does.
        engine.SetWholeSceneScaleMode(RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale);
        engine.WholeSceneScaleRequested = true;
        engine.WholeSceneScaleHybridStrictAffineHighRes = false;
        engine.LayerEnable = 1;
        engine.LayerConfig.uVRAMMask = engineB ? 127 : 511;
        auto& bg = engine.LayerConfig.uBGConfig[0];
        bg = {};
        bg.Type = 0;
        bg.Size[0] = bg.Size[1] = 16;
        bg.MapOffset = 8192;
        std::vector<u8> vram((engine.LayerConfig.uVRAMMask + 1) * 1024);
        std::fill(vram.begin(), vram.begin() + 32, 0x11);
        std::fill(std::begin(engine.UploadedBGPalette), std::end(engine.UploadedBGPalette), 0);
        engine.UploadedBGPalette[1] = 0x801F;
        engine.UploadedBGPalette[2] = 0xFC00;
        engine.UploadedBGPaletteValid = true;
        const auto upload = [&] {
            NonStupidBitField<1024> dirty(0, 1024);
            engine.BGVRAMUploadCache.FilterUnchanged(vram.data(), vram.size(), dirty);
            engine.BGVRAMUploadCache.RecordUpload(vram.data(), 0, vram.size());
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, engine.VRAMTex_BG);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1024, engine.LayerConfig.uVRAMMask + 1,
                            GL_RED_INTEGER, GL_UNSIGNED_BYTE, vram.data());
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, engine.PalTex_BG);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 65, GL_RGBA,
                            GL_UNSIGNED_SHORT_1_5_5_5_REV, engine.UploadedBGPalette);
            glBindBuffer(GL_UNIFORM_BUFFER, engine.LayerConfigUBO);
            glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(engine.LayerConfig), &engine.LayerConfig);
            const int rows[4] {};
            engine.PrerenderDirtyLayers(1, 0, rows, rows, 0);
        };
        const auto pixels = [&] {
            std::array<u8, 16 * 16 * 4 * 2> image;
            glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.BGLayerFB[0]);
            for (int attachment = 0; attachment < 2; ++attachment)
            {
                glReadBuffer(GL_COLOR_ATTACHMENT0 + attachment);
                glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE,
                             image.data() + attachment * 16 * 16 * 4);
            }
            return image;
        };
        upload();
        const auto original = pixels();
        auto draws = DrawArraysCalls;
        vram[32768] ^= 1;
        upload();
        Check(DrawArraysCalls == draws && pixels() == original,
              "postprocessing retains exact native color/metadata with hybrid affine disabled");
        engine.UploadedBGPalette[1] ^= 0x8000;
        upload();
        Check(DrawArraysCalls == draws + 1 && pixels() != original,
              "postprocessing redraws a referenced palette high-bit change immediately");
        const auto palette = pixels();
        vram[0] = 0x22;
        upload();
        Check(DrawArraysCalls == draws + 2 && pixels() != palette,
              "postprocessing redraws referenced tile changes immediately");
        draws = DrawArraysCalls;
        engine.NativeBGPrerenderTexture[0] = 0;
        upload();
        Check(DrawArraysCalls == draws + 1, "postprocessing requires native backing ownership");
        engine.SetWholeSceneScaleMode(mode);
        engine.WholeSceneScaleRequested = requested;
        engine.WholeSceneScaleHybridStrictAffineHighRes = affine;
        renderer.Reset();
        Check(glGetError() == GL_NO_ERROR, "postprocessing native artwork GL state");
        std::puts("[GL lifetime] postprocess native artwork: reuse, palette, tile, ownership passed");
    }
    static void BitmapCoveragePriority(GLRenderer& renderer)
    {
        renderer.Reset();
        auto& engine = *static_cast<GLRenderer2D*>(renderer.Rend2D_B.get());
        engine.DispCnt = 1u << 16;
        engine.LayerEnable = (1u << 2) | (1u << 3);
        for (int layer : {2, 3})
        {
            auto& cfg = engine.LayerConfig.uBGConfig[layer];
            cfg.Type = 5;
            cfg.Size[0] = cfg.Size[1] = 256;
            cfg.MapOffset = 0;
            engine.BGCnt[layer] = (1u << 14) | (layer - 2);
            for (int y = 0; y < 192; ++y)
            {
                engine.ScanlineConfig.uScanline[y].BGOffset[layer][0] = 0;
                engine.ScanlineConfig.uScanline[y].BGOffset[layer][1] = y * 256;
                engine.ScanlineConfig.uScanline[y].BGRotscale[layer - 2][0] = 256;
                engine.ScanlineConfig.uScanline[y].BGRotscale[layer - 2][2] = 0;
            }
        }
        std::vector<u8> pixels(128 * 1024, 0x80);
        const auto covered = [&] { return engine.CoveredByOpaqueBitmapBGLayerMask(0, 192, pixels.data(), pixels.size() - 1); };
        Check(covered() == (1u << 3), "opaque upper bitmap covers lower-priority bitmap");
        engine.BGCnt[3] &= ~3u;
        Check(covered() == 0, "equal-priority bitmap is not treated as an opaque cover");
        engine.BGCnt[3] |= 1;
        pixels[1] = 0;
        Check(covered() == 0, "one transparent sample prevents opaque coverage");
        pixels[1] = 0x80;
        engine.DispCnt |= 1u << 15;
        Check(covered() == 0, "OBJ window retains ordinary bitmap rendering");
        engine.DispCnt &= ~(1u << 15);
        engine.BlendCnt = 1u << 6;
        Check(covered() == 0, "blending retains ordinary bitmap rendering");
        engine.BlendCnt = 0;
        engine.BGCnt[2] |= 1u << 6;
        Check(covered() == 0, "mosaic prevents an opaque bitmap proof");
        engine.BGCnt[2] &= ~(1u << 6);
        engine.LayerEnable = (1u << 0) | (1u << 2);
        engine.LayerConfig.uBGConfig[0].Type = 0;
        Check(covered() == 0, "a lone bitmap cannot suppress a text layer");
        renderer.Reset();
        std::puts("[GL lifetime] bitmap coverage: priority, alpha, windows, effects, mosaic passed");
    }
    static void CaptureSpriteInvalidation(GLRenderer& renderer)
    {
        renderer.Reset();
        auto& a = *static_cast<GLRenderer2D*>(renderer.Rend2D_A.get());
        auto& b = *static_cast<GLRenderer2D*>(renderer.Rend2D_B.get());
        a.SpriteConfigDirty = b.SpriteConfigDirty = false;
        renderer.AllocCapture(0, 0, 3);
        Check(!a.SpriteConfigDirty && !b.SpriteConfigDirty,
              "capture allocation does not invalidate empty decoded sprite lists");
        Check(a.LayerConfigDirty && b.LayerConfigDirty,
              "capture allocation still invalidates BG capture mappings");
        a.NumSprites = 1;
        renderer.AllocCapture(0, 0, 3);
        Check(a.SpriteConfigDirty && !b.SpriteConfigDirty,
              "capture allocation invalidates an active main-engine sprite consumer");
        a.SpriteConfigDirty = false;
        a.NumSprites = 0;
        b.NumSprites = 1;
        renderer.AllocCapture(0, 0, 3);
        Check(!a.SpriteConfigDirty && b.SpriteConfigDirty,
              "capture allocation invalidates an active sub-engine sprite consumer");
        b.NumSprites = 0;
        renderer.AllocCapture(0, 0, 3);
        Check(b.SpriteConfigDirty, "empty-list optimization preserves pending sprite invalidation");
        // A later guest OAM write must still start a fresh decode, even if the
        // previous capture allocation found no sprite consumer.
        auto& gpu = renderer.GPU;
        const auto enabled = gpu.ScreensEnabled;
        const auto oamDirty = gpu.OAMDirty;
        gpu.ScreensEnabled = false;
        a.SpriteDispCnt = a.GPU2D.DispCnt;
        a.SpriteConfigDirty = a.SpriteDirty = false;
        gpu.WriteOAM<u16>(0, gpu.ReadOAM<u16>(0));
        a.DrawSprites(0);
        Check(a.SpriteDirty && !(gpu.OAMDirty & 1),
              "guest OAM writes still invalidate an empty decoded sprite list");
        gpu.ScreensEnabled = enabled;
        gpu.OAMDirty = oamDirty;
        renderer.Reset();
        Check(glGetError() == GL_NO_ERROR, "capture sprite invalidation GL state");
        std::puts("[GL lifetime] capture invalidation: empty, active, pending, later OAM write passed");
    }
    static void CheckComputeProjection()
    {
        auto nds = std::make_unique<NDS>();
        nds->Reset();
        auto& gpu = nds->GPU;
        gpu.SetRenderer(std::make_unique<GLRenderer>(*nds, true));
        auto& renderer = dynamic_cast<GLRenderer&>(gpu.GetRenderer());
        Vertex vertices[3]{};
        Polygon triangle{};
        TestScenes::SetTriangle(gpu.GPU3D, triangle, vertices);
        // A clipped edge can round differently on the two coordinate grids.
        vertices[2].HiresPosition[0] -= 16;
        for (int scale : {1, 2})
        {
            const auto raster = [&](bool hires)
            {
                RendererSettings settings{};
                settings.ScaleFactor = scale;
                settings.HiresCoordinates = hires;
                renderer.SetRenderSettings(settings);
                int current = 0, count = 0;
                while (renderer.NeedsShaderCompile()) renderer.ShaderCompileStep(current, count);
                gpu.GPU3D.RenderFrameIdentical = false;
                renderer.Start3DRendering();
                std::vector<u32> image(256 * 192 * scale * scale);
                glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
                glBindTexture(GL_TEXTURE_2D, renderer.OutputTex3D);
                glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
                glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
                return image;
            };
            const auto native = raster(false);
            Check((native == raster(true)) == (scale == 1),
                  "Compute uses subpixel coordinates only above native resolution");
        }
    }

    static void CheckSSAO(bool compute, int scale, bool native3D = false)
    {
        auto nds = std::make_unique<NDS>();
        nds->Reset();
        auto& gpu = nds->GPU;
        gpu.SetRenderer(std::make_unique<GLRenderer>(*nds, compute));
        auto& renderer = dynamic_cast<GLRenderer&>(gpu.GetRenderer());
        gpu.ScreensEnabled = gpu.ScreenSwap = gpu.GPU2D_A.Enabled = true;
        gpu.GPU2D_A.DispCnt = (1u << 16) | 0x108;
        gpu.GPU2D_A.LayerEnable = 1;
        gpu.MapVRAM_AB(0, 0x80);
        gpu.MapVRAM_AB(1, 0x80);
        gpu.GPU2D_A.DispCnt |= 1u << 18; // Source B reads a separate bank.
        std::memset(gpu.VRAM_B, 0x9f, 128 * 1024);
        TestScenes::SSAOScene scene(gpu.GPU3D);
        const int w = 256 * scale, h = 192 * scale;
        const std::vector<u32> marker(w * h, 0xFFFF00FF);
        const int width = WideMelon::Width() * scale;
        const int height = WideMelon::Height() * scale;
        const auto pixels = [&](GLuint texture, bool wide = false)
        {
            std::vector<u32> image(wide ? width * height : w * h);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glBindTexture(GL_TEXTURE_2D, texture);
            if (compute) glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
            return image;
        };
        const auto lcd = [&]()
        {
            void *top = nullptr, *bottom = nullptr;
            renderer.GetFramebuffers(&top, &bottom);
            std::vector<u32> image(width * height * 2);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            glBindTexture(GL_TEXTURE_2D_ARRAY, *static_cast<GLuint*>(top));
            glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
            return image;
        };
        RendererSettings settings{};
        settings.ScaleFactor = scale;
        settings.WholeScene2D.Enabled = native3D;
        settings.WholeScene2D.Mode = RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale;
        settings.WholeScene2D.FinalUpscaleRender3DNative = native3D;
        for (bool wBuffer : {false, true})
        {
            scene.SetWBuffer(wBuffer);
            std::vector<u32> raw;
            std::vector<u32> unshadedLCD, rawWide;
            constexpr u32 direct = 1u << 24, onlyB = 1u << 29, blend = (2u << 29) | 0x0808;
            constexpr u32 routes[] = {direct, onlyB, 0, blend};
            std::vector<u16> guest[std::size(routes)];
            std::vector<u32> retained[std::size(routes)];
            std::vector<u16> splitGuest;
            std::vector<u32> previous;
            for (int strength : {-1, 100, 200, 400, 0, -1})
            {
                const bool enabled = strength > 0;
                settings.SSAO = strength >= 0;
                settings.SSAOStrength = settings.SSAO ? strength : RendererSettings::DefaultSSAOStrength;
                gpu.GPU3D.RenderFrameIdentical = strength >= 200;
                renderer.SetRenderSettings(settings);
                int current = 0, count = 0;
                while (renderer.NeedsShaderCompile()) renderer.ShaderCompileStep(current, count);
                renderer.Start3DRendering();
                Check(bool(renderer.ShadedTex3D) == enabled, "SSAO only allocates on demand");
                Check(bool(renderer.ShadedWideTex3D) == (enabled && WideMelon::Enabled()),
                      "wide LCD texture only exists for expanded SSAO");
                if (WideMelon::Enabled())
                {
                    const auto full = pixels(renderer.WideOutputTex3D, true);
                    if (rawWide.empty()) rawWide = full;
                    Check(rawWide == full, "SSAO preserves wide capture source");
                    if (enabled)
                    {
                        const auto wide = pixels(renderer.ShadedWideTex3D, true);
                        const auto center = pixels(renderer.ShadedTex3D);
                        for (int y = 0; y < h; ++y)
                            Check(std::equal(center.begin() + y * w, center.begin() + (y + 1) * w,
                                             wide.begin() + (y + (height - h) / 2) * width + (width - w) / 2),
                                  "shaded LCD center matches full scene exactly");
                    }
                }
                if (raw.empty()) raw = pixels(renderer.OutputTex3D);
                Check(raw == pixels(renderer.OutputTex3D), "SSAO preserves original 3D texture");
                Check((raw != pixels(renderer.Display3DTexture())) == enabled, "SSAO changes LCD only when enabled");

                const auto frame = [&](u32 control, bool split = false)
                {
                    gpu.CaptureCnt = control;
                    gpu.StartScanline(0);
                    nds->CancelEvent(Event_LCD);
                    for (u32 y = 0; y < 192; ++y)
                    {
                        gpu.VCount = y;
                        if (split && y == 96) gpu.CaptureCnt |= direct;
                        renderer.DrawScanline(y);
                    }
                    gpu.StartScanline(192);
                    nds->CancelEvent(Event_LCD);
                    renderer.SwapBuffers();
                    return lcd();
                };
                const auto expected = frame(0);
                if (unshadedLCD.empty()) unshadedLCD = expected;
                Check(enabled ? scene.HasContactShadow(unshadedLCD, expected, scale) : expected == unshadedLCD,
                      "SSAO reaches the center and expanded LCD margin");
                if (strength >= 200)
                    Check(scene.HalfStrength(unshadedLCD, previous, expected), "Doubling SSAO strength doubles the LCD shadow");
                else
                    Check(!renderer.ShadedCompositeTex, "no extra target without shared capture");
                if (enabled) previous = expected;

                for (unsigned i = 0; i < std::size(routes); ++i)
                {
                    // Strength changes can retain the LCD target from an earlier
                    // capture. Mark it so we can distinguish reuse from a draw.
                    const GLuint cached = renderer.ShadedCompositeTex;
                    if (cached)
                    {
                        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
                        glBindTexture(GL_TEXTURE_2D, cached);
                        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, marker.data());
                    }
                    const auto display = frame((1u << 31) | (3u << 20) | routes[i]);
                    // Postprocessing can share its native input with source A.
                    // These frames must use the unshaded scene for both consumers.
                    const bool suppress = native3D && routes[i] != onlyB;
                    Check(display == (suppress ? unshadedLCD : expected), "active capture selects the correct LCD shading");
                    const bool shared = !native3D && (routes[i] == 0 || routes[i] == blend);
                    if (cached)
                    {
                        Check(renderer.ShadedCompositeTex == cached, "reuse the allocated LCD target");
                        Check((pixels(cached) != marker) == (enabled && shared),
                              "only shared Engine A capture redraws the LCD target");
                    }
                    else
                        Check(bool(renderer.ShadedCompositeTex) == (enabled && shared),
                              "only shared Engine A capture allocates the LCD target");
                    glBindFramebuffer(GL_READ_FRAMEBUFFER, renderer.CaptureOutput256FB[0]);
                    glReadBuffer(GL_COLOR_ATTACHMENT0);
                    std::vector<u32> highRes(w * h);
                    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, highRes.data());
                    if (retained[i].empty()) retained[i] = highRes;
                    Check(retained[i] == highRes, "SSAO preserves high-resolution capture feedback");
                    renderer.SyncVRAMCapture(0, 0, 3, true, false);
                    const auto* vram = reinterpret_cast<const u16*>(gpu.VRAM_A);
                    if (guest[i].empty()) guest[i].assign(vram, vram + 256 * 192);
                    Check(std::any_of(guest[i].begin(), guest[i].end(), [](u16 v){ return (v & 31) != 0; }) &&
                          std::equal(guest[i].begin(), guest[i].end(), vram), "SSAO preserves guest capture pixels");
                }
                // The first half is still a combined capture when the new
                // direct-3D control flushes it. Never reuse the full-frame LCD.
                frame((1u << 31) | (3u << 20), true);
                renderer.SyncVRAMCapture(0, 0, 3, true, false);
                const auto* vram = reinterpret_cast<const u16*>(gpu.VRAM_A);
                if (splitGuest.empty()) splitGuest.assign(vram, vram + 256 * 192);
                Check(std::equal(splitGuest.begin(), splitGuest.end(), vram),
                      "mid-frame source change preserves both unshaded capture ranges");
            }
        }
        Check(glGetError() == GL_NO_ERROR, "SSAO GL state");
    }

    static void CheckpointFeedback(GLRenderer& renderer)
    {
        constexpr unsigned bank = 3;
        constexpr u16 savedPixel = 0x9CE7;
        auto* vram = reinterpret_cast<u16*>(renderer.GPU.VRAM[bank]);
        const u16 previous = vram[0];
        GLuint readFB;
        glGenFramebuffers(1, &readFB);

        const auto readRaster = [&]()
        {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, readFB);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, renderer.OutputTex3D, 0);
            Check(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "3D output readable");
            u32 pixel = 0;
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &pixel);
            return pixel;
        };
        const auto checkFeedback = [&]()
        {
            renderer.AllocCapture(bank, 0, 3);
            Check(renderer.CaptureOutput256Valid[bank], "capture VRAM available for blending");
            glBindFramebuffer(GL_READ_FRAMEBUFFER, renderer.CaptureOutput256FB[bank]);
            u16 sourceB = 0;
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, &sourceB);
            Check(sourceB == savedPixel, "checkpoint preserves prior capture color and alpha");
        };

        auto& scene = renderer.GPU.GPU3D;
        scene.RenderNumPolygons = 0;
        scene.RenderClearAttr1 = 0x001F001F; // opaque red
        scene.RenderClearAttr2 = 0x7FFF;
        scene.RenderDispCnt = 0;
        vram[0] = savedPixel;
        renderer.PostSavestate(SavestateBoundary::Load);
        int current = 0, count = 0;
        while (renderer.NeedsShaderCompile()) renderer.ShaderCompileStep(current, count);
        const u32 expected = readRaster();
        Check((expected & 0xFF) != 0 && (expected & 0xFF00) == 0, "fixture renders red");
        checkFeedback();

        Savestate saved;
        renderer.GPU.DoSavestate(&saved);
        saved.Finish();
        Check(!saved.Error && readRaster() == expected, "saving preserves the live raster");
        checkFeedback();

        scene.RenderClearAttr1 = 0x001F03E0; // opaque green on the abandoned timeline
        scene.RenderFrameIdentical = false;
        renderer.Start3DRendering();
        Check(readRaster() != expected, "movement changes the live raster");
        vram[0] = 0;
        Savestate loaded(saved.Buffer(), saved.Length(), false);
        renderer.GPU.DoSavestate(&loaded);
        Check(!loaded.Error && readRaster() == expected, "load reconstructs the saved scene before capture");
        checkFeedback();
        // A completed full-size capture can carry detail between subpixels
        // that cannot be recovered from a serialized RGB555 word.
        auto& gpu = renderer.GPU;
        gpu.MapVRAM_CD(bank, 0x80);
        gpu.CaptureCnt = (1u << 31) | (3u << 20) | (bank << 16);
        gpu.StartScanline(0);
        gpu.NDS.CancelEvent(Event_LCD);
        Check(!renderer.RetainCheckpointCapture(), "do not snapshot an incomplete capture");
        gpu.VCount = 191;
        gpu.StartScanline(192);
        gpu.NDS.CancelEvent(Event_LCD);
        const u32 detail[] = {0xFF001234, 0xFF785634};
        const u32 changed[] = {0xFF000000, 0xFF000000};
        const auto upload = [&](const u32* data) {
            glBindTexture(GL_TEXTURE_2D_ARRAY, renderer.CaptureOutput256Tex);
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, bank, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, data);
        };
        upload(detail);
        auto& exact = renderer.MainVRAMDisplayExactProductEvent[bank];
        exact.Valid = true;
        exact.Serial = renderer.HighResDisplayCapture256Event[bank].Serial = 7;
        Check(renderer.RetainCheckpointCapture(), "retain completed feedback at enhanced resolution");
        upload(changed);
        renderer.PostSavestate(SavestateBoundary::Load);
        Check(!exact.Valid, "load alone cannot authorize another save's display image");
        const u16 guest = vram[0];
        renderer.RestoreCheckpointCapture();
        const auto verify = [&](GLuint fb) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
            u32 pixels[2] {};
            glReadPixels(0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            return pixels[0] == detail[0] && pixels[1] == detail[1];
        };
        Check(verify(renderer.CaptureOutput256FB[bank]), "restored enhanced feedback samples");
        Check(exact.Valid && exact.Serial == 7 && verify(renderer.HighResDisplayCaptureFullFB[bank]),
              "first restored LCD can use the same enhanced product");
        Check(vram[0] == guest, "restoring presentation cannot write guest VRAM");
        renderer.PostSavestate(SavestateBoundary::Load);
        checkFeedback();
        renderer.SetScaleFactor(1);
        Check(!renderer.CheckpointCapture[bank], "changing scale retires retained capture");
        vram[0] = previous;
        glDeleteFramebuffers(1, &readFB);
    }

    static void RestoredCaptureBank(GLRenderer& renderer)
    {
        constexpr unsigned bank = 3, start = 2;
        auto* vram = reinterpret_cast<u16*>(renderer.GPU.VRAM[bank]);
        const std::vector<u16> previous(vram, vram + 256 * 256);
        renderer.PostSavestate(SavestateBoundary::Load);
        for (unsigned i = 0; i < previous.size(); ++i)
            vram[i] = static_cast<u16>(i * 7919);
        renderer.AllocCapture(bank, start, 0);
        const auto checkImage = [&](GLuint fb, int width, unsigned offset)
        {
            const int scaled = width * renderer.ScaleFactor;
            std::vector<u16> pixels(scaled * scaled);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
            glReadPixels(0, 0, scaled, scaled, GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, pixels.data());
            for (int y = 0; y < scaled; ++y)
                for (int x = 0; x < scaled; ++x)
                    Check(pixels[y * scaled + x] == vram[offset + y / renderer.ScaleFactor * width + x / renderer.ScaleFactor],
                          "first capture preserves restored RGB555, alpha and offset");
        };
        checkImage(renderer.CaptureOutput256FB[bank], 256, 0);
        checkImage(renderer.CaptureOutput128FB[(bank << 2) | start], 128, start * 0x4000);

        // A narrow capture makes the wide texture unavailable. Once the GPU
        // owns the bank, an invalid wide texture must not import the CPU mirror.
        renderer.CaptureOutput256Valid[bank] = false;
        renderer.AllocCapture(bank, 0, 3);
        Check(!renderer.CaptureOutput256Valid[bank], "gameplay capture keeps stale-copy guard");
        renderer.PostSavestate(SavestateBoundary::FailedLoad);
        renderer.AllocCapture(bank, 0, 3);
        Check(!renderer.CaptureOutput256Valid[bank], "failed state I/O does not grant capture ownership");
        renderer.PostSavestate(SavestateBoundary::Load);
        renderer.Reset();
        renderer.AllocCapture(bank, 0, 3);
        Check(!renderer.CaptureOutput256Valid[bank], "ordinary reset clears restore ownership");
        std::copy(previous.begin(), previous.end(), vram);
        std::puts("[GL lifetime] checkpoint wide and narrow captures, failure and gameplay protection passed");
    }
    static void CaptureColorPrecision(GLRenderer& renderer)
    {
        std::vector<u8> input(256*192*4);
        for(int y=0;y<192;++y) for(int x=0;x<256;++x) {
            const size_t i=(y*256+x)*4;
            input[i]=x;input[i+1]=255-x;input[i+2]=(x*17)&255;input[i+3]=(x&1)?255:0;
        }
        GLuint texture=0;glGenTextures(1,&texture);glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D,texture);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,256,192,0,GL_RGBA,GL_UNSIGNED_BYTE,input.data());
        glActiveTexture(GL_TEXTURE1);glBindTexture(GL_TEXTURE_2D_ARRAY,renderer.AuxInputTex);
        renderer.CaptureConfig={};renderer.CaptureConfig.uInvCaptureSize[0]=1.f/256;
        renderer.CaptureConfig.uInvCaptureSize[1]=1.f/192;
        glBindBuffer(GL_UNIFORM_BUFFER,renderer.CaptureConfigUBO);
        glBufferSubData(GL_UNIFORM_BUFFER,0,sizeof(renderer.CaptureConfig),&renderer.CaptureConfig);
        glBindBufferBase(GL_UNIFORM_BUFFER,31,renderer.CaptureConfigUBO);
        const u16 vertices[]={0,192,0,192,256,0,256,0,256,192,256,192,
                              0,192,0,192,0,0,0,0,256,0,256,0};
        glBindBuffer(GL_ARRAY_BUFFER,renderer.CaptureVtxBuffer);
        glBufferSubData(GL_ARRAY_BUFFER,0,sizeof(vertices),vertices);
        glBindVertexArray(renderer.CaptureVtxArray);glUseProgram(renderer.CaptureShader);
        glBindFramebuffer(GL_FRAMEBUFFER,renderer.CaptureOutput256FB[0]);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);glReadBuffer(GL_COLOR_ATTACHMENT0);
        const int scale=renderer.ScaleFactor;
        glViewport(0,0,256*scale,256*scale);glDisable(GL_SCISSOR_TEST);
        glDisable(GL_BLEND);glDisable(GL_DITHER);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
        for (bool native : {false,true})
        {
            glUniform1i(renderer.CaptureQuantizeRGB555ULoc,native);
            glDrawArrays(GL_TRIANGLES,0,6);
            std::vector<u8> result(256*scale*192*scale*4);
            glReadPixels(0,0,256*scale,192*scale,GL_RGBA,GL_UNSIGNED_BYTE,result.data());
            for(int y=0;y<192*scale;++y) for(int x=0;x<256*scale;++x)
                for(int c=0;c<4;++c) {
                    const u8 source=input[((y/scale)*256+x/scale)*4+c];
                    Check(result[(y*256*scale+x)*4+c]==(c==3||!native?source:(source&~7)),
                          "capture keeps enhanced precision and matches RGB555 in native presentation");
                }
        }
        glBindFramebuffer(GL_FRAMEBUFFER,0);glDeleteTextures(1,&texture);
        Check(glGetError()==GL_NO_ERROR,"capture precision shader GL state");
        std::puts("[GL lifetime] all 256 capture values: native RGB555 and enhanced precision preserved");
    }
    static void Direct3DOverBitmap(GLRenderer& renderer)
    {
        renderer.Reset();
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        const auto oldAlgorithm = engine.WholeSceneScaleAlgorithm;
        engine.WholeSceneScaleAlgorithm = RendererSettings::GLScaleAlgorithm::Spline36;
        engine.UnitEnabled = true;
        engine.ForcedBlank = false;
        engine.DispCnt = (1u << 16) | 8;
        engine.LayerEnable = 9;
        engine.LayerConfig.uBGConfig[3].Type = 4;
        engine.WholeScenePlan.Selector.OverlaySuppressedDirect3D = true;
        engine.NativeProducts.Reset();
        engine.RecordWholeSceneNativeProductChunk(0, 192, {});
        for (auto& row : engine.ScanlineConfig.uScanline)
        {
            row = {};
            row.Enable3D = true;
            row.BGPrio[0] = 2;
            row.BGPrio[1] = row.BGPrio[2] = 4;
            row.BGPrio[3] = 3;
            row.WinRegs = 0x3f;
            row.BlendCnt = 0x2c41;
            row.BlendEffect = 1;
        }
        Check(engine.CanCompositeDirect3DOverBitmap(), "single bitmap below translucent 3D");
        auto& last = engine.ScanlineConfig.uScanline[191];
        const auto reject = [&](u32& field, u32 value, const char* reason) {
            const u32 saved = field;
            field = value;
            Check(!engine.CanCompositeDirect3DOverBitmap(), reason);
            field = saved;
        };
        reject(last.BlendCoef[1], 16, "0/16 must retain the ordinary overlay");
        reject(last.BlendCnt, 0x0c41, "transparent bitmap holes need a second-target backdrop");
        reject(last.BlendCnt, 0x2441, "bitmap must be a second target");
        reject(last.EnableOBJ, 1, "late sprite changes the stack");
        reject(last.WinMask, 1, "windowed blending needs native ownership");
        reject(last.BGPrio[3], 2, "ambiguous priority needs native ordering");
        reject(last.BGPrio[2], 3, "another background changes the stack");
        reject(last.BGMosaicEnable[0], 1, "mosaic changes 3D sampling");

        // Two samples inside each native pixel disagree on material alpha.
        // These exact results cannot be recovered from filtered native weights.
        GLuint raster = 0;
        glGenTextures(1, &raster);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, raster);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, engine.ScreenW, engine.ScreenH,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        std::swap(raster, renderer.OutputTex3D);
        const std::array<u32, 4> red = {0x000000F8, 0x080000F8, 0xA40000F8, 0xFF0000F8};
        const std::array<int, 4> weights = {0, 2, 21, 32};
        for (int shift : {16, 8})
        {
            const std::vector<u32> bg(256 * 192, 0xFF000000u | (248u << shift));
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, engine.NativeTopColorTex);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 192, GL_RGBA, GL_UNSIGNED_BYTE, bg.data());
            glBindTexture(GL_TEXTURE_2D, renderer.OutputTex3D);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, red.data());
            engine.UploadCompositorScanlines(0, 192);
            engine.RenderScreenWholeSceneFinalizeOverlayOperatorFullFrame(false, 0, 192);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.OutputFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            std::array<u32, 4> pixels {};
            glReadPixels(0, 0, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            for (size_t i = 0; i < pixels.size(); ++i)
            {
                const auto channel = [](int weight) -> u32 { return ((62 * weight + 16) / 32) * 4; };
                const u32 expected = 0xFF000000u | channel(weights[i]) | (channel(32 - weights[i]) << shift);
                Check(pixels[i] == expected, "per-sample 3D alpha over the current filtered bitmap");
            }
        }
        std::swap(raster, renderer.OutputTex3D);
        glDeleteTextures(1, &raster);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        engine.RecordWholeSceneNativeProductChunk(0, 1, {});
        Check(!engine.CanCompositeDirect3DOverBitmap(), "split frames need their original native products");
        engine.WholeSceneScaleAlgorithm = oldAlgorithm;
        renderer.Reset();
        Check(glGetError() == GL_NO_ERROR, "direct 3D over bitmap GL state");
    }

    static void HybridFallback3DCoverage(GLRenderer& renderer)
    {
        renderer.Reset();
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        const bool oldSplit = engine.WholeSceneScaleFinalUpscale3DSplitSemantics;
        const bool oldSharpen = engine.WholeSceneScaleFinalUpscale3DSharpenSplitCoverage;
        engine.WholeSceneScaleFinalUpscale3DSplitSemantics = true;
        engine.WholeSceneScaleFinalUpscale3DSharpenSplitCoverage = false;
        auto& row = engine.ScanlineConfig.uScanline[0];
        row.Enable3D = true;
        row.BGPrio[0] = 0;
        row.BGOffset[0][0] = 1;
        row.BlendCnt = row.BlendEffect = 0;
        row.BlendCoef[0] = row.BlendCoef[1] = row.BlendCoef[2] = 0;

        const auto put = [](GLuint texture, const std::array<u32,4>& pixels) {
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        };
        constexpr u32 blue = 0xFFF00000u, red = 0xFF0000F0u, half = 0xFF780078u;
        put(engine.NativeTopColorTex, {blue,blue,blue,blue});
        put(engine.NativeSecondColorTex, {0,0,0,0});
        // Backdrop at each pixel. The last pixel's window excludes Direct3D.
        put(engine.NativeMetaTex, {0x03000020,0x03000020,0x03000020,0x02000020});
        put(engine.NativeDirect3DCompositorTex, {red,red,red,red});
        put(engine.NativeDirect3DTex, {0xFF000000,0,0x80000000,0xFF000000});

        const auto read = [&](GLuint coverage) {
            engine.RenderNativeResolvedExactFinalToTexture(engine.NativeOutputTex,
                engine.NativeDirect3DCompositorTex, coverage);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.NativeExactFinalFB);
            glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, engine.NativeOutputTex, 0);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            std::array<u32,4> pixels {};
            glReadPixels(0, 0, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, engine.NativeExactFinalTex, 0);
            return pixels;
        };
        Check(read(engine.NativeDirect3DTex) == std::array<u32,4>{blue,half,red,blue},
              "Hybrid fallback preserves scrolled split coverage and window ownership");
        Check(read(0) == std::array<u32,4>{red,red,red,blue},
              "Hybrid metadata resolve without visual coverage retains the original material result");
        engine.WholeSceneScaleFinalUpscale3DSplitSemantics = oldSplit;
        engine.WholeSceneScaleFinalUpscale3DSharpenSplitCoverage = oldSharpen;
        renderer.Reset();
    }

    static void HybridLCDColourPrecision(GLRenderer& renderer)
    {
        renderer.Reset();
        const bool screens = renderer.GPU.ScreensEnabled;
        renderer.GPU.ScreensEnabled = true;
        renderer.DispCntA = renderer.DispCntB = 1u << 16;
        renderer.MasterBrightnessA = renderer.MasterBrightnessB = 0;
        std::fill(std::begin(renderer.FinalPassConfig.uScreenSwap),
                  std::end(renderer.FinalPassConfig.uScreenSwap), 0);

        GLuint texture;
        glGenTextures(1, &texture);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        std::array<std::array<u8, 4>, 64> input{};
        for (int code = 0; code < 64; ++code)
            input[code] = {u8(code * 4 + 1), u8((63 - code) * 4 + 2), u8(((code + 32) % 64) * 4 + 3), 255};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, input.size(), 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, input.data());

        for (unsigned movieMask = 0; movieMask < 4; ++movieMask)
        {
            // A detected bitmap movie may supply RGB888 independently on either LCD.
            renderer.MoviePlanes[0].bitmapColor = (movieMask & 1) != 0;
            renderer.MoviePlanes[1].bitmapColor = (movieMask & 2) != 0;
            for (auto purpose : {WholeSceneFinalPassPurpose::ScaledPresentation, WholeSceneFinalPassPurpose::NativeFallback})
            {
                renderer.RenderFinalPassToFramebuffer(0, 192, renderer.FPOutputFB[0], renderer.ScreenW,
                    renderer.ScreenH, renderer.ScaleFactor, texture, texture, purpose);
                glBindFramebuffer(GL_READ_FRAMEBUFFER, renderer.FPOutputFB[0]);
                for (int lcd = 0; lcd < 2; ++lcd)
                {
                    glReadBuffer(GL_COLOR_ATTACHMENT0 + lcd);
                    std::vector<std::array<u8, 4>> row(renderer.ScreenW);
                    glReadPixels(0, 1, renderer.ScreenW, 1, GL_RGBA, GL_UNSIGNED_BYTE, row.data());
                    // With screen swap clear, engine B drives the top LCD.
                    const bool movie = (movieMask & (lcd == 0 ? 2u : 1u)) != 0;
                    const bool enhanced = movie && purpose == WholeSceneFinalPassPurpose::ScaledPresentation;
                    for (size_t code = 0; code < input.size(); ++code)
                    {
                        const auto& actual = row[(2 * code + 1) * row.size() / (2 * input.size())];
                        auto expected = input[code];
                        if (!enhanced)
                        {
                            for (int channel = 0; channel < 3; ++channel)
                            {
                                const int rgb6 = expected[channel] >> 2;
                                expected[channel] = (rgb6 << 2) | (rgb6 >> 4);
                            }
                        }
                        Check(actual == expected, enhanced ? "movie LCD keeps the scaler's RGB8"
                                                          : "LCD expands all RGB6 codes by replicating the high bits");
                    }
                }
            }
        }
        renderer.MoviePlanes[0].bitmapColor = renderer.MoviePlanes[1].bitmapColor = false;
        renderer.DispCntA = 2u << 16;
        renderer.AuxUsageMask = 1;
        for (int i = 0; i < 256 * 256; ++i)
            renderer.AuxInputBuffer[0][i] = (i & 31) * 0x421;
        for (auto purpose : {WholeSceneFinalPassPurpose::ScaledPresentation,
                             WholeSceneFinalPassPurpose::NativeFallback,
                             WholeSceneFinalPassPurpose::PhysicalNativeInput})
        {
            renderer.RenderFinalPassToFramebuffer(0, 192, renderer.FPOutputFB[0], renderer.ScreenW,
                renderer.ScreenH, renderer.ScaleFactor, texture, texture, purpose);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, renderer.FPOutputFB[0]);
            glReadBuffer(GL_COLOR_ATTACHMENT1);
            std::vector<std::array<u8, 4>> row(renderer.ScreenW);
            glReadPixels(0, 1, renderer.ScreenW, 1, GL_RGBA, GL_UNSIGNED_BYTE, row.data());
            for (int x = 0; x < renderer.ScreenW; ++x)
            {
                const int rgb6 = ((x / renderer.ScaleFactor) & 31) << 1;
                const int expected = (rgb6 << 2) | (rgb6 >> 4);
                Check(row[x][0] == expected && row[x][1] == expected && row[x][2] == expected,
                      "raw VRAM recovers all RGB555 codes before LCD expansion");
            }
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glDeleteTextures(1, &texture);
        renderer.GPU.ScreensEnabled = screens;
        renderer.Reset();
        std::puts("[GL lifetime] all RGB6 codes and movie RGB888 passthrough checked on both LCDs");
    }
    static void CaptureBitmapLiveSprites(GLRenderer& renderer)
    {
        auto& gpu = renderer.GPU;
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        auto& regs = gpu.GPU2D_A;
        gpu.Reset();
        renderer.Reset();
        RendererSettings settings{};
        settings.ScaleFactor = 2;
        settings.WholeScene2D.Enabled = true;
        settings.WholeScene2D.Mode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        renderer.SetRenderSettings(settings);
        engine.SetWholeSceneScaleCaptureBacked(true);
        gpu.ScreensEnabled = regs.Enabled = true;
        gpu.ScreenSwap = false;
        std::fill(std::begin(renderer.FinalPassConfig.uScreenSwap),
                  std::end(renderer.FinalPassConfig.uScreenSwap), 0);

        // Capture a clean BG0 scene on A before the UI exists. Map it back
        // as BG2 at a nonzero bank boundary with a live affine sprite.
        gpu.MapVRAM_AB(0, 0x80);
        gpu.CaptureCnt = 0x80300010u;
        gpu.StartScanline(0);
        gpu.NDS.CancelEvent(Event_LCD);
        gpu.VCount = 191;
        gpu.StartScanline(192);
        gpu.NDS.CancelEvent(Event_LCD);
        renderer.AllocCapture(0, 0, 3);
        renderer.CaptureCnt = 0x80300010u;
        renderer.DispCntA = engine.DispCnt = (1u << 16) | (1u << 8) | 8u | 5u;
        engine.LayerEnable = 1;
        engine.LayerConfig.uBGConfig[0].Type = 6;
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, engine.OutputFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        const GLfloat red[] = {1, 0, 0, 1};
        glClearBufferfv(GL_COLOR, 0, red);
        renderer.DoCapture(0, 192);
        Check(renderer.ActiveCaptureBackgroundEpoch[1].Valid, "full capture retains a separate underlay");
        // Make the clean underlay distinct from both the completed frame
        // and the black backdrop. This fixture has no live 3D renderer.
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, renderer.ActiveCaptureBackgroundEpochFB[1]);
        const GLfloat blue[] = {0, 0, 1, 1};
        glClearBufferfv(GL_COLOR, 0, blue);
        // The other LCD has its own intervening capture. The BG still
        // points at the earlier bank and its matching display event.
        std::fill(std::begin(renderer.FinalPassConfig.uScreenSwap),
                  std::end(renderer.FinalPassConfig.uScreenSwap), 1);
        renderer.AllocCapture(3, 0, 3);
        renderer.CaptureCnt = 0x80330010u;
        renderer.DoCapture(0, 192);
        std::fill(std::begin(renderer.FinalPassConfig.uScreenSwap),
                  std::end(renderer.FinalPassConfig.uScreenSwap), 0);
        gpu.MapVRAM_AB(0, 0x89);
        gpu.MapVRAM_AB(1, 0x82);
        regs.ForcedBlank = false;
        regs.DispCnt = (1u << 16) | (1u << 12) | (1u << 10) | 5u;
        regs.LayerEnable = 20;
        regs.OBJEnable = true;
        regs.BlendCnt = 0;
        regs.BGCnt[2] = 0x4887;
        regs.BGRotA[0] = regs.BGRotD[0] = 256;
        regs.BGRotB[0] = regs.BGRotC[0] = 0;
        regs.BGXRefInternal[0] = 0;
        for (int i = 0; i < 128; ++i) gpu.WriteOAM<u16>(8*i, 0x200);
        gpu.WriteOAM<u16>(0, 0x100 | 40);
        gpu.WriteOAM<u16>(4, 0);
        gpu.WriteOAM<u16>(6, 0);
        gpu.WriteOAM<u16>(14, 256);
        gpu.WriteOAM<u16>(22, u16(-256));
        gpu.WriteOAM<u16>(30, 0);
        gpu.WritePalette<u16>(0x202, 0x03e0);
        for (int i = 0; i < 32; ++i) gpu.WriteVRAM_AOBJ<u8>(i, 0x11);

        const auto frame = [&](int x, bool enhance) {
            engine.SetWholeSceneScaleCaptureBacked(enhance);
            gpu.WriteOAM<u16>(2, x);
            for (int y = 0; y < 192; ++y)
            {
                gpu.VCount = y;
                regs.BGYRefInternal[0] = y * 256;
                engine.DrawSprites(y);
                engine.DrawScanline(y);
            }
            engine.VBlank();
            const auto sample = [&](int px) {
                glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.OutputFB);
                glReadBuffer(GL_COLOR_ATTACHMENT0);
                u8 pixel[4]{};
                glReadPixels((px + 4) * 2, 44 * 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
                return std::array<u8,3>{pixel[0],pixel[1],pixel[2]};
            };
            if (enhance)
            {
                Check(engine.WholeScenePlan.SelectedPath == WholeSceneRenderPath::CaptureBackedHandoff &&
                      engine.WholeSceneTrace.CaptureRenderAction == WholeSceneCaptureRenderAction::CompositeCurrentOverlay,
                      "fresh capture with a live sprite must reconstruct the overlay");
            }
            else
                Check(engine.WholeScenePlan.SelectedPath == WholeSceneRenderPath::NativeExactFloor,
                      "disabled capture enhancement exercises native fallback");
            const auto ui = sample(x);
            const auto bg = sample(x == 40 ? 80 : 40);
            const bool brighten = (regs.BlendCnt & 0xc0u) == 0x80u && regs.EVY;
            const bool darken = (regs.BlendCnt & 0xc0u) == 0xc0u && regs.EVY;
            const auto matches = [&](const auto& color, int channel, u32 target) {
                const bool selected = (regs.BlendCnt & target) != 0;
                for (int k=0; k<3; ++k)
                {
                    const int expected = k==channel ? (selected && darken ? 128 : 252) :
                        (selected && brighten ? 128 : 0);
                    if (std::abs(int(color[k])-expected)>6) return false;
                }
                return true;
            };
            if (enhance && (!matches(ui,1,16u) || !matches(bg,2,4u)))
                std::fprintf(stderr,"GL capture effect %04x UI %d,%d,%d BG %d,%d,%d\n",
                    regs.BlendCnt,ui[0],ui[1],ui[2],bg[0],bg[1],bg[2]);
            Check(matches(ui,1,16u) && (enhance ? matches(bg,2,4u) : bg[1]<50),
                  "fresh sprite and retained background have independent effects");
        };
        frame(40, true);
        Check(engine.CanOverlayLiveCaptureSprites(0), "aligned full-screen bitmap admits foreground sprites");
        auto& row = engine.ScanlineConfig.uScanline[44];
        row.BGOffset[2][0] = 256;
        Check(!engine.CanOverlayLiveCaptureSprites(0), "one shifted row rejects direct background reuse");
        row.BGOffset[2][0] = 0;
        row.BlendCnt = 0x90;
        row.BlendCoef[2] = 8;
        Check(engine.CanOverlayLiveCaptureSprites(0), "sprite brightness can use overlay endpoints");
        row.BlendCnt = 0x0450;
        row.BlendCoef[0] = row.BlendCoef[1] = 8;
        Check(!engine.CanOverlayLiveCaptureSprites(0), "active OBJ over BG alpha retains ordinary composition");
        row.BlendCnt = 0x2044;
        Check(!engine.CanOverlayLiveCaptureSprites(0), "BG over backdrop is a possible blend");
        row.BlendCoef[0] = row.BlendCoef[1] = row.BlendCoef[2] = 0;
        row.BlendCnt = 0;
        auto& sprite = engine.SpriteConfig.uOAM[0];
        sprite.Mosaic = 1;
        Check(engine.CanOverlayLiveCaptureSprites(0), "one-pixel mosaic does not change the UI");
        row.MosaicSize[3] = 1;
        Check(!engine.CanOverlayLiveCaptureSprites(0), "one row of vertical mosaic requires composition");
        row.MosaicSize[3] = 0;
        sprite.Mosaic = 0;
        const u32 priority = sprite.BGPrio;
        sprite.BGPrio = 2;
        row.BGPrio[2] = 1;
        Check(!engine.CanOverlayLiveCaptureSprites(0), "sprites behind the bitmap cannot become foreground");
        sprite.BGPrio = priority;
        row.BGPrio[2] = 3;
        frame(80, true);
        frame(40, false);
        frame(80, false);
        frame(40, true);
        regs.BlendCnt = 0x94;
        regs.EVY = 0;
        frame(80, true);
        regs.EVY = 8;
        for (u32 control : {0x84u,0x90u,0x94u,0xc4u,0xd0u,0xd4u})
        {
            regs.BlendCnt = control;
            frame(80, true);
        }
        regs.EVA = regs.EVB = 8;
        for (u32 control : {0x1044u,0x0250u,0x0441u})
        {
            regs.BlendCnt = control;
            frame(40, true);
        }
        regs.BlendCnt = 0x0450;
        regs.EVA = 16;
        regs.EVB = 0;
        frame(80, true);
        Check(glGetError() == GL_NO_ERROR, "live capture sprite GL state");
    }

    static void CaptureBackedPartialFrame(GLRenderer& renderer)
    {
        constexpr u32 bank = 0;
        constexpr int firstStart = 37, firstEnd = 81;
        constexpr int secondStart = 112, secondEnd = 159;
        auto& engine = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        auto& gpu = renderer.GPU;
        const bool oldScreens = gpu.ScreensEnabled;
        const bool oldCaptureEnabled = gpu.CaptureEnable;
        const bool oldSwap = gpu.ScreenSwap;
        const auto oldMode = engine.WholeSceneScaleMode;
        const bool oldScaleRequested = engine.WholeSceneScaleRequested;
        const bool oldCaptureBacked = engine.WholeSceneScaleCaptureBacked;
        renderer.Reset();

        gpu.ScreensEnabled = true;
        gpu.CaptureEnable = false;
        gpu.ScreenSwap = false;
        std::fill(std::begin(renderer.FinalPassConfig.uScreenSwap),
                  std::end(renderer.FinalPassConfig.uScreenSwap), 0);
        engine.SetWholeSceneScaleMode(RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale);
        engine.SetWholeSceneScaleRequested(true);
        engine.SetWholeSceneScaleCaptureBacked(true);
        engine.UnitEnabled = true;
        engine.ForcedBlank = false;
        engine.OBJEnable = false;
        engine.NumSprites = 0;
        engine.BlendCnt = 0;

        // Seed a deterministic Engine A source with visibly different rows,
        // then use the real capture and event-publication path. Publish
        // the GPU's page ownership as well as the GL capture product.
        const auto oldMapping = gpu.VRAMCNT[bank];
        const auto oldVCount = gpu.VCount;
        const auto oldControl = gpu.CaptureCnt;
        gpu.MapVRAM_AB(bank, 0x80);
        gpu.CaptureCnt = 0x80300010u;
        gpu.StartScanline(0);
        gpu.NDS.CancelEvent(Event_LCD);
        gpu.VCount = 191;
        gpu.StartScanline(192);
        gpu.NDS.CancelEvent(Event_LCD);
        // Leave LCDC before the auxiliary-input controls below. Otherwise
        // they read the retained capture as feedback instead of the upload.
        gpu.MapVRAM_AB(bank, 0x81);
        renderer.AllocCapture(bank, 0, 3);
        renderer.CaptureCnt = 0x80300010u;
        renderer.DispCntA = engine.DispCnt = (1u << 16) | (1u << 8) | (1u << 3);
        engine.LayerEnable = 1;
        engine.LayerConfig.uBGConfig[0].Type = 6;
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, engine.OutputFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        const GLfloat red[] = {1, 0, 0, 1};
        const GLfloat green[] = {0, 1, 0, 1};
        const GLfloat blue[] = {0, 0, 1, 1};
        glDisable(GL_SCISSOR_TEST);
        glClearBufferfv(GL_COLOR, 0, red);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 57 * engine.ScaleFactor, engine.ScreenW, 76 * engine.ScaleFactor);
        glClearBufferfv(GL_COLOR, 0, green);
        glDisable(GL_SCISSOR_TEST);
        // Mode 3 must upload B exactly as mode 2 does. Seed the actual
        // auxiliary input rather than relying on a texture left by a test.
        const u32 direct = renderer.CaptureCnt;
        for (u32 mode : {3u, 2u})
        {
            const u16 b = mode == 3 ? 0xfc00 : 0x83e0;
            std::fill_n(renderer.AuxInputBuffer[0], 256 * 256, b);
            renderer.CaptureCnt = (direct & ~31u) | (mode << 29) | 0x0808;
            renderer.DoCapture(0, 192);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, renderer.CaptureOutput256FB[bank]);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            u8 pixel[4]{};
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            Check(pixel[0] == 128 && pixel[mode == 3 ? 2 : 1] == 128 && pixel[3] == 255,
                  "both blend modes combine A with the current VRAM input");
        }
        renderer.CaptureCnt = direct;
        renderer.DoCapture(0, 192);

        const auto& event = renderer.HighResDisplayCapture256Event[bank];
        const u64 eventSerial = event.Serial;
        const GLuint product = renderer.HighResDisplayCaptureFullTex[bank];
        Check(event.Valid && eventSerial && product &&
              event.RejectReason == GLRenderer::HighResCaptureRejectReason::None &&
              event.SourceKind == GLRenderer::HighResCaptureSourceKind::CleanEngineA2DOutput &&
              (event.ProductMask & GLRenderer::HighResCaptureProductFullEquivalent),
              "capture-band fixture publishes a full Engine A product");

        const auto read = [&](GLuint texture) {
            std::vector<u8> pixels(engine.ScreenW * engine.ScreenH * 4);
            glBindTexture(GL_TEXTURE_2D, texture);
            glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            return pixels;
        };
        const auto captured = read(product);
        const auto rowSize = static_cast<size_t>(engine.ScreenW) * 4;
        Check(captured[0] > captured[1] &&
              captured[60 * engine.ScaleFactor * rowSize + 1] >
                  captured[60 * engine.ScaleFactor * rowSize],
              "captured source contains distinct row markers");

        // Replay the renderer's cached BG2 state for two disjoint bands. The
        // untouched blue rows detect overdraw, and the stripe detects Y shifts.
        engine.DispCnt = (1u << 16) | (1u << 10) | 5;
        engine.LayerEnable = 1u << 2;
        engine.LayerConfig.uBGConfig[0].Type = 0;
        engine.BGCnt[2] = 0x4084;
        auto& bitmap = engine.LayerConfig.uBGConfig[2];
        bitmap.Type = 8;
        bitmap.TileOffset = bank;
        bitmap.MapOffset = 0;
        bitmap.Size[0] = bitmap.Size[1] = 256;
        engine.ScanlineConfig = {};
        for (int y = 0; y < 192; ++y)
        {
            if ((y < firstStart || y >= firstEnd) && (y < secondStart || y >= secondEnd))
                continue;
            auto& row = engine.ScanlineConfig.uScanline[y];
            for (auto& priority : row.BGPrio) priority = ~0u;
            row.BGPrio[2] = 0;
            row.BGRotscale[0][0] = row.BGRotscale[0][3] = 256;
            row.BGOffset[2][1] = y * 256;
        }
        Check(!engine.CanUseCaptureBitmap(bank, false), "two identity bands do not prove the full screen");
        engine.DispCnt |= 0xe000u;
        for (int y = firstStart; y < firstEnd; ++y)
        {
            auto& row = engine.ScanlineConfig.uScanline[y];
            row.WinRegs = 0x24242424u;
            row.WinMask = 2u;
            row.OBJWindowEnabled = 1u;
        }
        Check(engine.CanUseCaptureBitmap(bank, false, firstStart, firstEnd),
              "a window that passes the bitmap and effects in every region permits direct presentation");
        Check(!engine.CanUseCaptureBitmap(bank, true, firstStart, firstEnd),
              "windowed overlays still require composition");
        auto& endRow = engine.ScanlineConfig.uScanline[firstEnd - 1];
        for (int shift : {0, 8, 16, 24})
        {
            for (u32 bit : {4u, 32u})
            {
                endRow.WinRegs ^= bit << shift;
                Check(!engine.CanUseCaptureBitmap(bank, false, firstStart, firstEnd),
                      "a single region on the final row can mask the bitmap or effects");
                endRow.WinRegs ^= bit << shift;
            }
        }
        engine.DispCnt &= ~0xe000u;
        for (int y = firstStart; y < firstEnd; ++y)
        {
            auto& row = engine.ScanlineConfig.uScanline[y];
            row.WinRegs = row.WinMask = row.OBJWindowEnabled = 0;
        }
        auto& lastX = engine.ScanlineConfig.uScanline[firstEnd-1].BGOffset[2][0];
        lastX = 128;
        Check(!engine.CanUseCaptureBitmap(bank, false, firstStart, firstEnd),
              "a fractional shift on the final row rules out a direct band copy");
        lastX = 0;
        engine.WholeSceneScaleState = engine.ClassifyWholeSceneScalePath();
        Check(engine.WholeSceneScaleState == WholeSceneScaleEligibility::CaptureBackedBG,
              "captured BG is eligible for Source-A replacement");

        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, engine.OutputFB);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glClearBufferfv(GL_COLOR, 0, blue);
        auto expected = read(engine.OutputTex);
        const auto replayBand = [&](int start, int end) {
            engine.RenderScreen(start, end);
            const auto& trace = engine.WholeSceneTrace;
            Check(engine.WholeScenePlan.ExecutionKind == WholeSceneOutputExecutionKind::CaptureBackedPlan &&
                  engine.WholeScenePlan.ExecutionYStart == start &&
                  engine.WholeScenePlan.ExecutionYEnd == end &&
                  engine.PreparedPresentation.Path == WholeSceneRenderPath::SourceACaptureReplacement &&
                  engine.PreparedPresentation.YStart == start && engine.PreparedPresentation.YEnd == end &&
                  trace.CaptureProductKind == WholeSceneCaptureProductKind::FullCaptureProduct &&
                  trace.CaptureProductUseAccepted &&
                  trace.SourceAChosenProductCaptureEventSerial == eventSerial &&
                  trace.SourceAChosenProductCaptureBank == bank,
                  "partial band must consume the accepted capture event");
            const auto first = start * engine.ScaleFactor * rowSize;
            const auto last = end * engine.ScaleFactor * rowSize;
            std::copy(captured.begin() + first, captured.begin() + last, expected.begin() + first);
            Check(read(engine.OutputTex) == expected, "capture-backed rendering changes exactly the requested rows");
        };
        replayBand(firstStart, firstEnd);
        replayBand(secondStart, secondEnd);

        // The old area test accepted duplicate tiles with a missing cell.
        // OAM encodes the bottom row of this grid with signed Y = -128.
        const auto oldSprites = engine.SpriteConfig;
        const auto oldLayers = engine.LayerEnable;
        engine.LayerEnable = 16;
        engine.OBJEnable = true;
        engine.NumSprites = 12;
        for (int i = 0; i < 12; ++i)
        {
            const int x = (3 - i % 4) * 64, y = i / 4 * 64;
            auto& s = engine.SpriteConfig.uOAM[i];
            s = {};
            s.Type = 4;
            s.OBJMode = 3;
            s.PalOffset = 16;
            s.Rotscale = ~0u;
            s.TileOffset = y*512 + x*2;
            s.TileStride = bank;
            s.Position[0] = x;
            s.Position[1] = s8(y);
            s.Size[0] = s.Size[1] = s.BoundSize[0] = s.BoundSize[1] = 64;
        }
        const auto proof = [&]() { return engine.BuildVisibleOBJCaptureDebug(); };
        Check(proof().FullScreen, "reversed 4x3 bitmap OBJ grid is an identity LCD");
        auto& tile = engine.SpriteConfig.uOAM[9];
        const auto original = tile;
        tile = engine.SpriteConfig.uOAM[10];
        Check(!proof().FullScreen && !proof().FullWidthTopStrip, "duplicate tile leaves a hole");
        tile = original;
        tile.TileOffset ^= 16;
        Check(!proof().FullScreen, "misaddressed OBJ is not an LCD copy");
        tile = original;
        tile.PalOffset = 8;
        Check(!proof().FullScreen, "translucent bitmap needs real composition");
        engine.NumSprites = 8;
        Check(!proof().FullScreen && proof().FullWidthTopStrip, "exact 256x128 strip keeps its own route");

        // Hidden non-capture OBJs behind earlier opaque full-alpha bitmap OBJs
        // on a CleanEngineA2DOutput full capture stay occluded; in-front,
        // OBJ-window, or non-opaque-source sprites must still reject.
        tile = original;
        for (int i = 0; i < 12; ++i)
            engine.SpriteConfig.uOAM[i].BGPrio = 1;
        engine.NumSprites = 13;
        auto& extra = engine.SpriteConfig.uOAM[12];
        extra = {};
        extra.Type = 0;
        extra.OBJMode = 0;
        extra.BGPrio = 1;
        extra.Rotscale = ~0u;
        extra.Position[0] = 0;
        extra.Position[1] = 0;
        extra.Size[0] = extra.Size[1] = extra.BoundSize[0] = extra.BoundSize[1] = 8;
        Check(proof().NonCaptureSpriteCount == 0 && proof().RejectReason == 0,
              "hidden non-capture OBJ occluded behind earlier opaque bitmap OBJs is allowed");
        extra.BGPrio = 0;
        Check(proof().NonCaptureSpriteCount == 1 && proof().RejectReason == 10,
              "higher-priority non-capture OBJ in front of bitmap OBJs must reject");
        extra.BGPrio = 1;
        extra.OBJMode = 2;
        Check(proof().NonCaptureSpriteCount == 1 && proof().RejectReason == 10,
              "OBJ window sprite must never be treated as occluded");
        extra.OBJMode = 0;
        const auto savedSourceKind = renderer.HighResDisplayCapture256Event[bank].SourceKind;
        renderer.HighResDisplayCapture256Event[bank].SourceKind = GLRenderer::HighResCaptureSourceKind::CleanOutput3D;
        Check(proof().NonCaptureSpriteCount == 1 && proof().RejectReason == 10,
              "non-opaque capture source must not ignore occluded non-capture OBJs");
        renderer.HighResDisplayCapture256Event[bank].SourceKind = savedSourceKind;

        engine.SpriteConfig = oldSprites;
        engine.LayerEnable = oldLayers;
        engine.OBJEnable = false;
        engine.NumSprites = 0;
        renderer.NotifyVRAMWrite(bank, 0, 2, true);
        Check(!renderer.HighResDisplayCapture256Event[bank].Valid,
              "changed CPU VRAM write invalidates HighResDisplayCapture256Event");
        renderer.AllocCapture(bank, 0, 3);
        Check(engine.ChooseWholeSceneCaptureBackedPlan(firstStart, firstEnd).Kind ==
                  WholeSceneCaptureBackedPlanKind::None,
              "a new capture allocation removes the old event from partial-band selection");

        gpu.MapVRAM_AB(bank, oldMapping);
        gpu.VCount = oldVCount;
        gpu.CaptureCnt = oldControl;
        renderer.Reset();
        engine.SetWholeSceneScaleMode(oldMode);
        engine.SetWholeSceneScaleRequested(oldScaleRequested);
        engine.SetWholeSceneScaleCaptureBacked(oldCaptureBacked);
        gpu.ScreensEnabled = oldScreens;
        gpu.CaptureEnable = oldCaptureEnabled;
        gpu.ScreenSwap = oldSwap;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        Check(glGetError() == GL_NO_ERROR, "capture-backed partial-frame GL state");
    }

    static void CaptureReadbackReuse(GLRenderer& renderer)
    {
        constexpr u32 bank = 0;
        auto& gpu = renderer.GPU;
        auto* vram = gpu.VRAM[bank];
        const std::vector<u8> original(vram, vram + 0x20000);
        const auto originalDirty = gpu.VRAMDirty[bank];
        const GLfloat red[] = {1, 0, 0, 1};
        const GLfloat blue[] = {0, 0, 1, 1};
        auto fill = [&](GLuint fb, const GLfloat* color) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);
            glDisable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glClearBufferfv(GL_COLOR, 0, color);
        };

        // Exercise the separate 128-wide texture and a wrapped 256-wide capture.
        for (u32 len : {0u, 2u})
        {
            constexpr u32 start = 3;
            const GLuint fb = len == 0 ? renderer.CaptureOutput128FB[start] : renderer.CaptureOutput256FB[bank];
            renderer.AllocCapture(bank, start, len);
            fill(fb, red);
            const size_t reads = CaptureReadbacks;
            renderer.SyncVRAMCapture(bank, start, len, true, false);
            Check(CaptureReadbacks > reads && gpu.VRAMDirty[bank][start * 64], "initial capture readback reaches native VRAM");
            const size_t afterRead = CaptureReadbacks;
            const size_t draws = DrawArraysCalls;
            const std::vector<u8> expected(vram, vram + 0x20000);
            gpu.VRAMDirty[bank][start * 64] = false;
            renderer.WideFeedbackSerial[bank] = 7;
            renderer.LastDisplayCapture256Debug[bank].Valid = true;
            renderer.SyncVRAMCapture(bank, start, len, true, true, CaptureSync::BeforeWrite);
            Check(CaptureReadbacks == afterRead && DrawArraysCalls == draws, "completed pre-write sync skips the transfer and downscale");
            Check(std::memcmp(vram, expected.data(), expected.size()) == 0 && gpu.VRAMDirty[bank][start * 64],
                  "reused readback preserves native bytes and dirty tracking");
            Check(renderer.WideFeedbackSerial[bank] == 0 && !renderer.LastDisplayCapture256Debug[bank].Valid,
                  "reused readback still invalidates capture metadata");

            // A read issued while capture is in progress cannot prove coherence.
            renderer.SyncVRAMCapture(bank, start, len, false, false);
            fill(fb, blue);
            // Simulate scanout rows staged before a write invalidates the capture.
            // A wrapped capture also owns row zero; a 128-wide capture at block 3 does not.
            const u32 row = 4;
            const s8 allocation = (bank << 2) | start;
            const s16 offset = start * 64;
            constexpr u16 stale = 0x1234;
            auto* aux = renderer.AuxInputBuffer[0];
            for (u32 y : {row, row + 1, row + 2, 0u})
                aux[y * 256] = stale;
            renderer.DisplayCaptureRows[row] = {offset, allocation, true};
            renderer.DisplayCaptureRows[row + 1] = {offset, s8(allocation + 4), true}; // same offset, another bank
            renderer.DisplayCaptureRows[row + 2] = {};          // guest pixels already sampled
            renderer.DisplayCaptureRows[0] = {0, allocation, true};
            const size_t partialReads = CaptureReadbacks;
            renderer.SyncVRAMCapture(bank, start, len, true, true, CaptureSync::BeforeWrite);
            Check(CaptureReadbacks > partialReads && std::memcmp(vram, expected.data(), expected.size()) != 0,
                  "a partial readback cannot stand in for a completed capture");
            Check(aux[row * 256] != stale && std::memcmp(aux + row * 256, vram + (row + offset) * 512, 512) == 0 &&
                  !renderer.DisplayCaptureRows[row].pending, "refresh the pending scanline from the native readback");
            Check(aux[(row + 1) * 256] == stale && aux[(row + 2) * 256] == stale,
                  "preserve other-bank and raw scanout samples");
            Check(len == 0 ? aux[0] == stale : (aux[0] != stale && std::memcmp(aux, vram, 512) == 0),
                  "repair only rows within the capture's wrapped bank range");
        }

        renderer.DisplayCaptureRows[4] = {188, 3, true};
        renderer.DisplayCaptureRows[0] = {0, 0, true};
        renderer.CaptureCnt = 3u << 18;
        renderer.DoCapture(0, 128);
        Check(!renderer.DisplayCaptureRows[4].pending && renderer.DisplayCaptureRows[0].pending,
              "128-wide capture writes retire scanout samples at their DS bank offset");
        renderer.SyncVRAMCapture(bank, 0, 0, true, false);
        renderer.CaptureCnt = 0;
        renderer.DoCapture(0, 128);
        const size_t beforeWrite = CaptureReadbacks;
        renderer.SyncVRAMCapture(bank, 0, 0, true, true, CaptureSync::BeforeWrite);
        Check(CaptureReadbacks == beforeWrite + 1, "a later capture draw invalidates an earlier readback");
        std::memcpy(vram, original.data(), original.size());
        gpu.VRAMDirty[bank] = originalDirty;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        renderer.Reset();
        Check(glGetError() == GL_NO_ERROR, "capture readback reuse GL state");
    }

    static void CopiedCaptureStorage(GLRenderer& renderer)
    {
        renderer.ClearCopiedCaptures();
        std::vector<u8> bytes(CaptureCopyTracker::ImageBytes, 0xFF);
        const auto source = renderer.HighResDisplayCaptureFullTex[0];
        const GLfloat red[] = {1,0,0,1}, blue[] = {0,0,1,1};
        auto fill = [&](const GLfloat* color) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, renderer.HighResDisplayCaptureFullFB[0]);
            glDrawBuffer(GL_COLOR_ATTACHMENT0);glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glClearBufferfv(GL_COLOR,0,color);
        };
        fill(red);
        const auto slot = renderer.CopiedCaptures.Store(0x18000, bytes.data());
        Check(renderer.RetainCopiedCaptureProduct(slot,0), "retain copied capture pixels");
        const auto texture = renderer.CopiedCaptureProducts[slot].Texture;
        const auto framebuffer = renderer.CopiedCaptureProducts[slot].Framebuffer;
        const auto created = Textures.Created;
        fill(blue);
        Check(renderer.RetainCopiedCaptureProduct(slot,0), "reuse copied capture storage");
        Check(Textures.Created==created && renderer.CopiedCaptureProducts[slot].Texture==texture,
              "copied capture refresh reuses its owned allocation");
        glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);glReadBuffer(GL_COLOR_ATTACHMENT0);
        std::array<u8,4> pixel{};glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
        Check(pixel==std::array<u8,4>{0,0,255,255}, "copied capture contains current source pixels");
        // Ordinary captures are sufficient when no enhanced 2D product exists.
        // Keep the source FBO array and the owned 2D snapshot independent.
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, renderer.CaptureOutput256FB[0]);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glClearBufferfv(GL_COLOR,0,red);
        Check(renderer.RetainCopiedCaptureProduct(slot,0,false), "retain ordinary capture without a scaler");
        glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
        Check(pixel==std::array<u8,4>{255,0,0,255}, "ordinary capture snapshot uses the correct source");
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, renderer.CaptureOutput256FB[0]);
        glClearBufferfv(GL_COLOR,0,blue);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
        Check(pixel==std::array<u8,4>{255,0,0,255}, "later capture writes cannot overwrite retained pixels");
        Check(Textures.Created==created, "ordinary and enhanced snapshots reuse the same owned storage");
        const auto other = renderer.CopiedCaptures.Store(0x38000, bytes.data());
        FailScratchAllocation=true;
        Check(!renderer.RetainCopiedCaptureProduct(other,0), "failed copied capture allocation is rejected");
        FailScratchAllocation=false;
        while(glGetError()!=GL_NO_ERROR) {}
        Check(!renderer.CopiedCaptureProducts[other].Texture && !renderer.CopiedCaptureProducts[other].Framebuffer,
              "failed copied capture allocation releases partial ownership");
        Check(renderer.RetainCopiedCaptureProduct(other,0), "copied capture allocation can retry");
        renderer.Reset();
        Check(!glIsTexture(texture) && !glIsFramebuffer(framebuffer) && glIsTexture(source),
              "reset deletes copied products without deleting borrowed capture sources");
        Check(renderer.CopiedCaptures.Get(slot).Generation==0, "reset invalidates copied RAM provenance");
        const auto resized = renderer.CopiedCaptures.Store(0x18000, bytes.data());
        Check(renderer.RetainCopiedCaptureProduct(resized,0), "copied capture can restart after reset");
        const auto oldTexture=renderer.CopiedCaptureProducts[resized].Texture;
        const int oldScale=renderer.ScaleFactor;
        renderer.SetScaleFactor(oldScale+1);
        Check(!glIsTexture(oldTexture) && renderer.CopiedCaptures.Get(resized).Generation==0,
              "resolution changes invalidate copied products and provenance together");
        renderer.SetScaleFactor(oldScale);
        Check(glGetError()==GL_NO_ERROR,"copied capture resource GL state");
        std::puts("[GL lifetime] copied capture pixels, reuse, failed allocation, reset, resize passed");
    }
    static void CopiedWideCaptureStorage(GLRenderer& renderer)
    {
        auto& engine = *static_cast<GLRenderer2D*>(renderer.Rend2D_B.get());
        renderer.ClearCopiedCaptures();
        std::vector<u8> bytes(CaptureCopyTracker::ImageBytes, 0xFF);
        const auto slot = renderer.CopiedCaptures.Store(0x18000, bytes.data());
        auto& product = renderer.CopiedCaptureProducts[slot];
        auto& state = renderer.WideCapture[0];
        const WideCaptureStrips strips {WideMelon::Width(), WideMelon::CaptureOverlap()};
        const int width = WideMelon::Rectangular() ? WideMelon::Width() * renderer.WideSourceScale :
            WideMelon::Vertical() ? renderer.ScreenW : strips.PackedWidth() * renderer.ScaleFactor;
        const int height = WideMelon::Rectangular() ? WideMelon::Height() * renderer.WideSourceScale :
            WideMelon::Vertical() ? (WideMelon::Height()-192+2*WideMelon::VerticalCaptureOverlap()) * renderer.ScaleFactor :
            renderer.ScreenH;
        glGenTextures(1, &renderer.WideCaptureTex[0]);
        glBindTexture(GL_TEXTURE_2D, renderer.WideCaptureTex[0]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
        glGenFramebuffers(1,&renderer.WideCaptureFB[0]);
        glBindFramebuffer(GL_FRAMEBUFFER,renderer.WideCaptureFB[0]);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,renderer.WideCaptureTex[0],0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
        const GLfloat red[]={1,0,0,1},blue[]={0,0,1,1};
        glClearBufferfv(GL_COLOR,0,red);
        state.Serial=product.EventSerial=renderer.HighResDisplayCapture256Event[0].Serial=73;
        state.FullWidth=WideMelon::Vertical();
        state.HorizontalBorders[50]=1;state.VerticalBorders[80]=2;
        renderer.RetainCopiedWideCaptureProduct(slot,0);
        const GLuint owned=product.WideTexture;
        const size_t allocations=Textures.Created;
        renderer.RetainCopiedWideCaptureProduct(slot,0);
        Check(product.WideTexture==owned && Textures.Created==allocations,
              "copied expanded capture reuses owned storage");
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,renderer.WideCaptureFB[0]);
        glClearBufferfv(GL_COLOR,0,blue);
        state={}; // Reading/reusing the source bank must not affect the RAM copy.
        glBindFramebuffer(GL_READ_FRAMEBUFFER,product.WideFramebuffer);glReadBuffer(GL_COLOR_ATTACHMENT0);
        std::array<u8,4> pixel{};glReadPixels(width-1,height-1,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
        Check(pixel==std::array<u8,4>{255,0,0,255},"copied expanded pixels survive source bank reuse");
        Check(product.WideState.HorizontalBorders[50]==1 && product.WideState.VerticalBorders[80]==2,
              "copied margins retain their own border provenance");
        engine.CopiedBitmapProof.Slot=slot;engine.CopiedBitmapLayer=2;
        engine.CopiedBitmapAppliedGeneration=renderer.CopiedCaptures.Get(slot).Generation;
        engine.CopiedBitmapAppliedEvent=73;
        GLuint texture=0;int layer=-1;
        Check(renderer.ResolveWideCapture(engine,0,192,layer,texture)==&product.WideState &&
              texture==owned && layer==2,"verified copied frame selects its own expanded capture");
        Check(!renderer.ResolveWideCapture(engine,0,191,layer,texture),"partial display cannot borrow a full-frame copy");
        engine.CopiedBitmapAppliedEvent=74;
        Check(!renderer.ResolveWideCapture(engine,0,192,layer,texture),"different capture event cannot borrow old margins");
        engine.CopiedBitmapAppliedEvent=73;
        renderer.CopiedCaptures.Invalidate(slot);
        Check(!renderer.ResolveWideCapture(engine,0,192,layer,texture),"overwritten RAM invalidates copied margins");
        renderer.CopiedCaptures.Store(0x18000,bytes.data());
        Check(!renderer.ResolveWideCapture(engine,0,192,layer,texture),"slot reuse cannot match a previous generation");
        // Reusing a slot for a capture without margins must discard old metadata.
        renderer.RetainCopiedWideCaptureProduct(slot,0);
        Check(!product.WideState.Serial,"missing wide source clears prior margin provenance");
        engine.CopiedBitmapAppliedGeneration=renderer.CopiedCaptures.Get(slot).Generation;
        engine.CopiedBitmapAppliedEvent=product.EventSerial=0;
        Check(!renderer.ResolveWideCapture(engine,0,192,layer,texture),"missing capture serial cannot expose a reused texture");
        state.Serial=renderer.HighResDisplayCapture256Event[0].Serial=75;
        state.FullWidth=WideMelon::Vertical();
        const auto failed=renderer.CopiedCaptures.Store(0x38000,bytes.data());
        FailScratchAllocation=true;
        renderer.RetainCopiedWideCaptureProduct(failed,0);
        FailScratchAllocation=false;
        while(glGetError()!=GL_NO_ERROR) {}
        const auto& failedProduct=renderer.CopiedCaptureProducts[failed];
        Check(!failedProduct.WideTexture && !failedProduct.WideFramebuffer && !failedProduct.WideState.Serial,
              "failed expanded snapshot releases partial storage");
        const GLuint borrowed=renderer.WideCaptureTex[0];
        renderer.ClearCopiedCaptures();
        Check(!glIsTexture(owned) && glIsTexture(borrowed),"clearing copied margins leaves capture bank ownership intact");
        engine.CopiedBitmapAppliedGeneration=0;
        glBindFramebuffer(GL_FRAMEBUFFER,0);
        Check(glGetError()==GL_NO_ERROR,"copied expanded capture GL state");
    }
    static void RectangularBorders(GLRenderer& renderer)
    {
        const int scale=renderer.ScaleFactor,w=WideMelon::Width()*scale,h=WideMelon::Height()*scale;
        const int left=(w-256*scale)/2,top=(h-192*scale)/2;
        const bool savedExpand=WideMelon::ExpandNarrowBorders;
        glDisable(GL_SCISSOR_TEST); glDisable(GL_DITHER);
        const GLfloat scenery[]={20.f/255,40.f/255,60.f/255,1};
        const GLfloat native[]={220.f/255,80.f/255,100.f/255,1};
        const GLenum outputs[]={GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};
        for(int mode=0;mode<5;++mode)
        {
            WideMelon::ExpandNarrowBorders=mode<2;
            const u8 width=mode==0?2:mode==3?1:mode==4?7:0;
            for(int y=0;y<192;++y) for(int screen=0;screen<2;++screen)
            {
                const int sides=(y/(screen?11:7))%4;
                renderer.WideHorizontalRepair[y][screen]={u8((sides&1)?width:0),u8((sides&2)?width:0)};
            }
            for(int x=0;x<256;++x) for(int screen=0;screen<2;++screen)
                renderer.WideNarrowBorderColumns[x][screen]=mode==1?0:(x/(screen?17:13))%4;
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,renderer.WideOutputFB[renderer.BackBuffer]);
            glDrawBuffers(2,outputs);
            glBindFramebuffer(GL_READ_FRAMEBUFFER,renderer.FPOutputFB[renderer.BackBuffer]);
            for(int screen=0;screen<2;++screen)
            {
                glColorMaski(screen,GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
                glClearBufferfv(GL_COLOR,screen,scenery);
            }
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,renderer.FPOutputFB[renderer.BackBuffer]);
            glDrawBuffers(2,outputs);
            for(int screen=0;screen<2;++screen) glClearBufferfv(GL_COLOR,screen,native);
            renderer.CopyWideCenter();
            glBindFramebuffer(GL_READ_FRAMEBUFFER,renderer.WideOutputFB[renderer.BackBuffer]);
            for(int screen=0;screen<2;++screen)
            {
                glReadBuffer(outputs[screen]);
                std::vector<u8> pixels(w*h*4);glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
                for(int y=0;y<h;++y) for(int x=0;x<w;++x)
                {
                    const int nx=(x-left)/scale,ny=(y-top)/scale;
                    const bool inside=x>=left&&x<left+256*scale&&y>=top&&y<top+192*scale;
                    const u8 rows=inside?(ny/(screen?11:7))%4:0;
                    const u8 cols=inside?renderer.WideNarrowBorderColumns[nx][screen]:0;
                    const bool border=inside&&((nx<width&&(rows&1))||(nx>=256-width&&(rows&2))||
                        (mode<2&&((ny<2&&(cols&1))||(ny>=190&&(cols&2)))));
                    const std::array<u8,4> expected=inside&&!border?std::array<u8,4>{220,80,100,255}:
                        std::array<u8,4>{20,40,60,255};
                    Check(std::memcmp(pixels.data()+(y*w+x)*4,expected.data(),4)==0,
                        "rectangular native center preserves only proved border overlap on all four sides");
                }
            }
        }
        WideMelon::ExpandNarrowBorders=savedExpand;
        Check(glGetError()==GL_NO_ERROR,"rectangular four-side center copy GL state");
        std::puts("[GL lifetime] rectangular four-side center copy, corners, disabled option passed");
    }
    static void CaptureProbeIsolation(GLRenderer& renderer)
    {
        renderer.Reset(); // CSV diagnostics consume initialized OAM/engine state.
        std::string header, row;
        const auto originalCapture = renderer.CaptureCnt;
        renderer.CaptureCnt = 0; // Complete 128x128 source-A display capture.
        Check(!renderer.IsCaptureLumaProbeEnabled(), "content probe defaults off");
        for (int i = 0; i < 10; ++i)
        {
            renderer.ReadWholeScene2DTimingCSV(header, row);
            renderer.ResetWholeSceneFrameTiming();
            renderer.DoCapture(0, 128);
        }
        Check(renderer.GetCaptureLumaProbeReadbackCount() == 0 && !renderer.LastCaptureNativeLumaDebug.Valid,
              "CSV logging must never arm the content probe");
        renderer.SetCaptureLumaProbeEnabled(true);
        renderer.DoCapture(0, 64);
        Check(renderer.GetCaptureLumaProbeReadbackCount() == 0, "partial capture does not read back luma");
        renderer.DoCapture(64, 128);
        Check(renderer.GetCaptureLumaProbeReadbackCount() == 1 && renderer.LastCaptureNativeLumaDebug.Valid,
              "explicit diagnostic probe reads the completed capture");
        renderer.SetCaptureLumaProbeEnabled(false);
        renderer.ResetWholeSceneFrameTiming();
        renderer.ReadWholeScene2DTimingCSV(header, row);
        renderer.DoCapture(0, 128);
        Check(renderer.GetCaptureLumaProbeReadbackCount() == 1 && !renderer.LastCaptureNativeLumaDebug.Valid,
              "disabling the probe takes effect immediately, including while logging");
        renderer.CaptureCnt = originalCapture;
    }
    static void PoisonScratchAfterEviction(GLRenderer2D& engine)
    {
        // Evict all previous sizes, and leave visible garbage in every retained
        // allocation. Forced reconstruction must still reproduce current art.
        glActiveTexture(GL_TEXTURE0);
        for (int index = 0; index < 2; ++index)
            for (int i = 0; i <= engine.Scratch.ReconstructionScratchEntries; ++i)
            {
                Check(engine.Scratch.EnsureWorkTexture(index,13+i,17), "scratch eviction before reconstruction");
                std::vector<float> poison((13+i)*17*4,1.0f);
                glTexSubImage2D(GL_TEXTURE_2D,0,0,0,13+i,17,GL_RGBA,GL_FLOAT,poison.data());
            }
        for (int i = 0; i <= engine.Scratch.ReconstructionScratchEntries; ++i)
        {
            const int w = 13+i, h = 17;
            Check(engine.Scratch.EnsureResultTexture(w*2,h*2) &&
                  engine.Scratch.EnsureAlphaTextures(w,h,4), "result/alpha eviction before reconstruction");
            for (int role = 0; role < 4; ++role)
            {
                const GLuint texture = role == 0 ? engine.Scratch.ResultTexture() : engine.Scratch.AlphaTexture(role-1);
                const int scale = role == 0 ? 2 : role == 1 ? 1 : 4;
                std::vector<float> poison(w*h*scale*scale*4,1.0f);
                glBindTexture(GL_TEXTURE_2D,texture);
                glTexSubImage2D(GL_TEXTURE_2D,0,0,0,w*scale,h*scale,GL_RGBA,GL_FLOAT,poison.data());
            }
        }
    }

    static void UniformUploads(GLRenderer& renderer)
    {
        auto& classic = static_cast<GLRenderer3D&>(*renderer.Rend3D);
        const auto saved = classic.ShaderConfig;
        for (int value : {0x31, 0x32, 0x32, 0x33})
        {
            std::memset(&classic.ShaderConfig, value, sizeof(classic.ShaderConfig));
            glBindBuffer(GL_UNIFORM_BUFFER, 0);
            const auto uploads = UniformUploadsCount;
            classic.UploadShaderConfig();
            Check(UniformUploadsCount == uploads + 1, "one direct upload per Classic shader configuration");
            GLint binding = 0;
            glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, 0, &binding);
            Check(static_cast<GLuint>(binding) == classic.ShaderConfigUBO, "Classic shader binding is preserved");
            glBindBuffer(GL_UNIFORM_BUFFER, classic.ShaderConfigUBO);
            std::array<unsigned char, sizeof(classic.ShaderConfig)> actual{};
            glGetBufferSubData(GL_UNIFORM_BUFFER, 0, actual.size(), actual.data());
            Check(std::memcmp(actual.data(), &classic.ShaderConfig, actual.size()) == 0,
                  "Classic uniform buffer contains the complete current payload");
        }
        classic.ShaderConfig = saved;
        classic.UploadShaderConfig();
        Check(glGetError() == GL_NO_ERROR, "Classic uniform uploads");
        std::puts("[GL lifetime] Classic direct uniform uploads passed");
    }

    static void ResultAlphaScratchStorage(GLRenderer& renderer, bool engineB)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        const auto acquire = [&](int w, int h) {
            glActiveTexture(GL_TEXTURE0);
            Check(engine.Scratch.EnsureResultTexture(w*2,h*2) &&
                  engine.Scratch.EnsureAlphaTextures(w,h,4), "result/alpha scratch allocation");
            std::array<GLuint,4> names{engine.Scratch.ResultTexture(),
                engine.Scratch.AlphaTexture(0),engine.Scratch.AlphaTexture(1),engine.Scratch.AlphaTexture(2)};
            for (int role = 0; role < 4; ++role)
            {
                glBindTexture(GL_TEXTURE_2D,names[role]);
                GLint actualW = 0, actualH = 0;
                glGetTexLevelParameteriv(GL_TEXTURE_2D,0,GL_TEXTURE_WIDTH,&actualW);
                glGetTexLevelParameteriv(GL_TEXTURE_2D,0,GL_TEXTURE_HEIGHT,&actualH);
                const int scale = role == 0 ? 2 : role == 1 ? 1 : 4;
                Check(actualW == w*scale && actualH == h*scale, "each scratch role preserves exact dimensions");
            }
            return names;
        };
        const int sizes[][2] = {{64,64},{256,192},{32,64}};
        std::array<GLuint,4> warm[3];
        for (int i = 0; i < 3; ++i) warm[i] = acquire(sizes[i][0],sizes[i][1]);
        const auto created = Textures.Created, storage = TextureStorageCalls;
        for (int repeat = 0; repeat < 3; ++repeat)
            for (int i = 0; i < 3; ++i)
                Check(acquire(sizes[i][0],sizes[i][1]) == warm[i], "warm result and alpha texture names persist");
        Check(Textures.Created == created && TextureStorageCalls == storage,
              "alternating sprite/background sizes perform no warm result/alpha allocation");
        Check(engine.Scratch.EnsureResultTexture(8,8), "result input allocation");
        const auto input = engine.Scratch.ResultTexture();
        std::array<float,8*8*4> pattern{}, actual{};
        for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = float(i%16)/16;
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,8,8,GL_RGBA,GL_FLOAT,pattern.data());
        for (int i = 0; i < 6; ++i)
            Check(engine.Scratch.EnsureAlphaTextures(13+i,17,4), "alpha eviction pressure");
        glBindTexture(GL_TEXTURE_2D,input);
        glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_FLOAT,actual.data());
        Check(actual == pattern, "alpha allocation cannot evict a live RGB input");
        for (auto* set : {&engine.Scratch.CuNNyResultScratch,&engine.Scratch.AlphaScratch[0],&engine.Scratch.AlphaScratch[1],&engine.Scratch.AlphaScratch[2]})
        {
            u64 bytes = 0; int count = 0;
            for (auto& entry : set->Entries) { bytes += entry.Bytes(); count += entry.Texture != 0; }
            Check(bytes <= engine.Scratch.ReconstructionResultBudget && count <= engine.Scratch.ReconstructionScratchEntries,
                  "each result/alpha role obeys retention limits");
        }
        Check(engine.Scratch.EnsureResultTexture(1024,1025), "oversized result working texture");
        const auto large = engine.Scratch.ResultTexture();
        const auto largeStorage = TextureStorageCalls;
        Check(engine.Scratch.EnsureResultTexture(1024,1025) && engine.Scratch.ResultTexture() == large &&
              TextureStorageCalls == largeStorage, "oversized result reused");
        for (auto& entry : engine.Scratch.CuNNyResultScratch.Entries) Check(!entry.Texture, "oversized result drops retained small entries");
        Check(engine.Scratch.EnsureResultTexture(8,8) && !engine.Scratch.CuNNyResultScratch.Large.Texture,
              "return to ordinary dimensions releases oversized result");
        const auto normal = engine.Scratch.ResultTexture();
        engine.ResolvedOrdinaryOBJValid = engine.ResolvedOrdinaryOBJArtworkChecked = true;
        engine.Reset();
        Check(!engine.ResolvedOrdinaryOBJValid && !engine.ResolvedOrdinaryOBJArtworkChecked,
              "reset invalidates ordinary output and dependency signature");
        engine.SetScaleFactor(3); engine.SetScaleFactor(2);
        Check(engine.Scratch.EnsureResultTexture(8,8) && engine.Scratch.ResultTexture() == normal,
              "dimension-keyed result storage survives reset and scale changes");
        const auto beforeInvalid = Textures.Created;
        GLint maximum = 0; glGetIntegerv(GL_MAX_TEXTURE_SIZE,&maximum);
        Check(!engine.Scratch.EnsureAlphaTextures(0,8,4) &&
              !engine.Scratch.EnsureAlphaTextures(8,8,3) &&
              !engine.Scratch.EnsureAlphaTextures(maximum,8,4) &&
              !engine.Scratch.EnsureResultTexture(maximum+1,8), "invalid result/alpha sizes rejected");
        Check(Textures.Created == beforeInvalid, "invalid result/alpha requests allocate nothing");
        const auto live = Textures.Live.size();
        FailScratchAllocation = true;
        const bool ok = engine.Scratch.EnsureAlphaTextures(63,61,4);
        FailScratchAllocation = false;
        Check(!ok && Textures.Live.size() <= live, "failed alpha allocation releases its name");
        Check(engine.Scratch.EnsureAlphaTextures(63,61,4), "alpha recovers after storage allocation failure");
        Check(glGetError() == GL_NO_ERROR, "result/alpha scratch GL operations");
        std::printf("[GL lifetime] bounded result/alpha scratch engine %c passed\n",engineB?'B':'A');
    }

    static void OrdinarySpriteSurface(GLRenderer& renderer, bool engineB,
                                      RendererSettings::GLScaleAlgorithm algorithm)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        engine.SetScaleFactor(2);
        engine.WholeSceneScaleRequested = true;
        engine.WholeSceneScaleHybridStrictAffineHighRes = true;
        engine.WholeSceneScaleHybridStrictAffineSourceEnhancement = true;
        engine.SetWholeSceneScaleHybridStrictAffineConnectedSources(false);
        engine.WholeSceneScaleAlgorithm = algorithm;
        engine.AffineAlpha = RendererSettings::ResolveAffineAlphaReconstruction(
            RendererSettings::AffineAlphaReconstruction::Automatic,algorithm);
        const auto enhancement = engine.CurrentStrictAffineSourceEnhancementDecision(true);
        const int model = RendererSettings::IsGLArtCNNAlgorithm(algorithm)
            ? RendererSettings::GetGLArtCNNModelIndex(algorithm)
            : RendererSettings::IsGLCuNNyAlgorithm(algorithm) ? RendererSettings::GetGLCuNNyModelIndex(algorithm) : -1;
        engine.NumSprites = 3;
        engine.SpriteUseMosaic = false;
        engine.SpriteConfig.uVRAMMask = engineB ? 127 : 255;
        const u32 mask = (engine.SpriteConfig.uVRAMMask<<10)|1023;
        engine.UploadedOBJVRAM.resize(mask+1);
        engine.SpriteConfig.uRotscale[0][0] = engine.SpriteConfig.uRotscale[0][3] = 256;
        engine.SpriteConfig.uRotscale[0][1] = engine.SpriteConfig.uRotscale[0][2] = 0;
        const auto upload = [&](bool bumpGeneration = true) {
            if (bumpGeneration) ++engine.SpriteSourceGeneration;
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,engine.VRAMTex_OBJ);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,1024,engine.SpriteConfig.uVRAMMask+1,
                GL_RED_INTEGER,GL_UNSIGNED_BYTE,engine.UploadedOBJVRAM.data());
            glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D,engine.PalTex_OBJ);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,256,17,GL_RGBA,GL_UNSIGNED_SHORT_1_5_5_5_REV,engine.UploadedOBJPalette);
            glBindBuffer(GL_UNIFORM_BUFFER,engine.SpriteConfigUBO);
            glBufferSubData(GL_UNIFORM_BUFFER,0,sizeof(engine.SpriteConfig),&engine.SpriteConfig);
            engine.PrerenderSprites();
        };
        const auto prepare = [&](bool reused) {
            engine.WholeSceneTrace = {};
            Check(engine.RenderResolvedOrdinaryOBJProduct(0,192,enhancement,model), "ordinary surface reconstruction");
            Check(engine.WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReused == reused,
                  "ordinary surface invalidates exactly when its dependencies change");
        };
        const auto read = [&] {
            std::vector<unsigned char> pixels(engine.ScreenW*engine.ScreenH*4);
            glBindFramebuffer(GL_READ_FRAMEBUFFER,engine.ResolvedOrdinaryOBJFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glReadPixels(0,0,engine.ScreenW,engine.ScreenH,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
            // Ownership/material metadata must survive hits too, not only RGBA.
            std::vector<unsigned char> metadata(256*192*4*3);
            glBindFramebuffer(GL_READ_FRAMEBUFFER,engine.ResolvedOrdinaryOBJNativeLayerFB);
            for (int layer = 0; layer < 3; ++layer)
            {
                glReadBuffer(GL_COLOR_ATTACHMENT0+layer);
                glReadPixels(0,0,256,192,GL_RGBA,GL_UNSIGNED_BYTE,metadata.data()+layer*256*192*4);
            }
            pixels.insert(pixels.end(),metadata.begin(),metadata.end());
            return pixels;
        };
        const auto forced = [&] {
            const auto cached = read();
            engine.ResolvedOrdinaryOBJValid = false;
            PoisonScratchAfterEviction(engine);
            prepare(false);
            Check(read() == cached, "ordinary surface cache equals forced current reconstruction after poisoned scratch");
        };
        for (int variant = 0; variant < 4; ++variant)
        {
            const bool eightBit = variant != 0;
            const u32 palette = !eightBit ? 32 : variant == 1 ? 0 : variant == 2 ? 1 : 16;
            std::fill(engine.UploadedOBJVRAM.begin(),engine.UploadedOBJVRAM.end(),eightBit?1:0x11);
            for (int p = 0; p < 17*256; ++p) engine.UploadedOBJPalette[p] = (p*71)&0xFFFF;
            for (int i = 0; i < 3; ++i)
            {
                auto& source = engine.SpriteConfig.uOAM[i]; source = {};
                source.Rotscale = i == 2 ? 0 : u32(-1);
                source.Type = eightBit ? 1 : 0; source.PalOffset = palette;
                source.Size[0] = source.Size[1] = source.BoundSize[0] = source.BoundSize[1] = 16;
                source.Position[0] = i*20;
                source.TileOffset = i == 0 ? mask-31 : i*4096;
                source.TileStride = eightBit ? 256 : 128;
                engine.SpriteOAMIndex[i] = i;
            }
            engine.ResolvedOrdinaryOBJValid = false;
            upload(); prepare(false); prepare(true); forced();
            const auto original = read();
            bool visible = false;
            for (size_t p = 3; p < size_t(engine.ScreenW*engine.ScreenH*4); p += 4) visible |= original[p] != 0;
            Check(visible, "ordinary surface fixture contains visible reconstructed artwork");
            // The affine sprite begins at x=40. Its padded replacement
            // region reaches the ordinary sprite at x=20..35, even though
            // their native bounds do not overlap.
            engine.WholeSceneTrace = {};
            Check(!engine.PrepareLocalizedOrdinaryOBJ(40,0,56,16,model),
                  "a distant ordinary layer must not launch a localized merge");
            Check(engine.PrepareLocalizedOrdinaryOBJ(28,0,68,28,model) &&
                  engine.WholeSceneTrace.StrictAffineResolvedOBJOrdinaryProductReused,
                  "the patch margin must preserve the filtered ordinary layer");
            engine.SpriteBandCount = 1;
            Check(!engine.PrepareLocalizedOrdinaryOBJ(28,0,68,28,model),
                  "a historical sprite band cannot be replaced by live OAM");
            engine.SpriteBandCount = 0;
            engine.SpriteConfig.uOAM[1].Position[1] = u32(-8);
            upload(false);
            Check(engine.PrepareLocalizedOrdinaryOBJ(28,0,68,6,model),
                  "a wrapped ordinary sprite reaches the top of the patch");
            engine.SpriteConfig.uOAM[1].Position[1] = 0;
            upload(false);
            prepare(false);
            upload(); prepare(true);
            engine.UploadedOBJVRAM[40000] ^= 255;
            engine.UploadedOBJVRAM[8192] ^= 255; // affine-only sprite
            engine.UploadedOBJPalette[1000] ^= 0xFFFF;
            upload(); prepare(true);
            Check(read() == original, "unrelated and affine-only writes preserve ordinary output");
            const u32 referenced = eightBit ? palette*256+1 : palette+1;
            engine.UploadedOBJPalette[referenced] ^= 0x8000;
            upload(); prepare(false); forced();
            engine.UploadedOBJPalette[referenced] ^= 0x1F;
            upload(); prepare(false);
            Check(read() != original, "ordinary palette animation reaches the output immediately");
            forced();
            // Different indices with identical RGB and opacity have identical
            // reconstruction inputs; do not lose this reuse opportunity.
            engine.UploadedOBJPalette[referenced+1] = engine.UploadedOBJPalette[referenced];
            upload(); prepare(true);
            engine.UploadedOBJVRAM[4096] = eightBit ? 2 : 0x22;
            upload(); prepare(true); forced();
            engine.UploadedOBJVRAM[4096] = 0;
            upload(); prepare(false); forced();
            const u32 transparent = eightBit ? palette*256 : palette;
            engine.UploadedOBJPalette[transparent] ^= 0x4210;
            upload(); prepare(false); forced();
            engine.SpriteConfig.uOAM[1].Position[0] += 3;
            upload(false); prepare(false); forced();
            engine.SpriteConfig.uOAM[1].Flip[0] = 1;
            upload(false); prepare(false); forced();
            engine.SpriteConfig.uOAM[1].BGPrio = 2;
            upload(false); prepare(false); forced();
            engine.SpriteConfig.uOAM[1].OBJMode = 1;
            upload(false); prepare(false); forced();
            engine.SpriteConfig.uOAM[1].Rotscale = 0;
            upload(false); prepare(false); forced();
            engine.SpriteConfig.uOAM[1].Rotscale = u32(-1);
            upload(false); prepare(false);
            engine.SpriteConfig.uOAM[1].Mosaic = 1;
            Check(!engine.RenderResolvedOrdinaryOBJProduct(0,192,enhancement,model), "unsupported ordinary material remains rejected");
            engine.SpriteConfig.uOAM[1].Mosaic = 0;
        }
        Check(glGetError() == GL_NO_ERROR, "ordinary surface cache GL operations");
        std::printf("[GL lifetime] ordinary surface engine %c algorithm %d passed\n",engineB?'B':'A',int(algorithm));
    }

    static void ReconstructionScratchStorage(GLRenderer& renderer, bool engineB)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        glActiveTexture(GL_TEXTURE0);
        const auto acquire = [&](int index, int w, int h) {
            Check(engine.Scratch.EnsureWorkTexture(index,w,h), "scratch allocation");
            GLint actualW = 0, actualH = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D,0,GL_TEXTURE_WIDTH,&actualW);
            glGetTexLevelParameteriv(GL_TEXTURE_2D,0,GL_TEXTURE_HEIGHT,&actualH);
            Check(actualW == w && actualH == h, "scratch preserves exact sampling dimensions");
            return engine.Scratch.WorkTexture(index);
        };
        // Animal Crossing: two CuNNy textures, then four NNEDI3 sizes. Once
        // warm, the whole sequence must allocate nothing and reuse every name.
        const int sizes[][3] = {{0,256,128},{1,256,128},{0,64,128},
                                {1,128,128},{0,128,256},{1,256,256}};
        GLuint warm[6]{};
        for (int i = 0; i < 6; ++i) warm[i] = acquire(sizes[i][0],sizes[i][1],sizes[i][2]);
        const auto created = Textures.Created;
        const auto storageCalls = TextureStorageCalls;
        for (int repeat = 0; repeat < 3; ++repeat)
            for (int i = 0; i < 6; ++i)
                Check(acquire(sizes[i][0],sizes[i][1],sizes[i][2]) == warm[i], "warm scratch reused");
        Check(Textures.Created == created, "warm reconstruction allocates no textures");
        Check(TextureStorageCalls == storageCalls, "warm reconstruction does not redefine texture storage");

        const GLuint input = acquire(1,8,8);
        std::array<float,8*8*4> pattern{}, read{};
        for (size_t i = 0; i < pattern.size(); ++i) pattern[i] = float(i%16)/16;
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,8,8,GL_RGBA,GL_FLOAT,pattern.data());
        const auto bounded = [&] {
            for (auto& index : engine.Scratch.CuNNyScratch)
            {
                u64 bytes = 0; int count = 0;
                for (auto& entry : index) { bytes += entry.Bytes(); count += entry.Texture != 0; }
                Check(bytes <= engine.Scratch.ReconstructionScratchBudget, "retained scratch byte limit");
                Check(count <= engine.Scratch.ReconstructionScratchEntries, "retained scratch entry limit");
            }
            Check(glIsTexture(input), "output eviction preserves other ping-pong input");
        };
        // Entry pressure, then byte pressure (two allocations cannot coexist).
        for (int i = 0; i < 12; ++i) { acquire(0,16+i,16); bounded(); }
        acquire(0,1024,1024); bounded();
        acquire(0,1024,1025); bounded();
        const GLuint recent = acquire(0,32,32);
        acquire(0,33,32); acquire(0,34,32); acquire(0,35,32);
        acquire(0,32,32); acquire(0,36,32);
        Check(acquire(0,32,32) == recent, "scratch eviction respects recency");
        bounded();

        const GLuint large = acquire(0,2048,1025);
        Check(acquire(0,2048,1025) == large, "oversized working allocation reused");
        for (auto& entry : engine.Scratch.CuNNyScratch[0])
            Check(!entry.Texture, "oversized request releases ordinary pool for its index");
        bounded();
        acquire(0,2048,1026); bounded();
        acquire(0,8,8);
        Check(!engine.Scratch.CuNNyLargeScratch[0].Texture, "oversized scratch released at ordinary sizes");
        glBindTexture(GL_TEXTURE_2D,input);
        glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_FLOAT,read.data());
        Check(read == pattern, "eviction preserves input texels");
        engine.Reset();
        engine.SetScaleFactor(3); engine.SetScaleFactor(2);
        Check(acquire(1,8,8) == input, "reset and scale changes retain dimension-keyed scratch");

        const auto beforeInvalid = Textures.Created;
        Check(!engine.Scratch.EnsureWorkTexture(-1,8,8) &&
              !engine.Scratch.EnsureWorkTexture(2,8,8) &&
              !engine.Scratch.EnsureWorkTexture(0,0,8) &&
              !engine.Scratch.EnsureWorkTexture(0,8,-1), "invalid scratch requests rejected");
        GLint maximum = 0; glGetIntegerv(GL_MAX_TEXTURE_SIZE,&maximum);
        Check(!engine.Scratch.EnsureWorkTexture(0,maximum+1,8), "unsupported scratch dimensions rejected");
        Check(Textures.Created == beforeInvalid, "invalid requests do not allocate");
        const auto live = Textures.Live.size();
        FailScratchAllocation = true;
        const bool allocated = engine.Scratch.EnsureWorkTexture(0,63,61);
        FailScratchAllocation = false;
        Check(!allocated && Textures.Live.size() == live, "failed scratch allocation releases its name");
        acquire(0,63,61);
        Check(glGetError() == GL_NO_ERROR, "scratch storage GL operations");
        std::printf("[GL lifetime] bounded scratch engine %c: reuse, eviction, dimensions, reset, failure passed\n",engineB?'B':'A');
    }

    static void BackgroundArtworkCache(GLRenderer& renderer, bool engineB,
                                       RendererSettings::GLScaleAlgorithm algorithm)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        engine.SetWholeSceneDebugViewsActive(true);
        engine.WholeSceneScaleRequested = true;
        engine.WholeSceneScaleHybridStrictAffineHighRes = true;
        engine.WholeSceneScaleAlgorithm = algorithm;
        engine.AffineAlpha = RendererSettings::ResolveAffineAlphaReconstruction(
            RendererSettings::AffineAlphaReconstruction::Automatic, algorithm);
        engine.WholeSceneScaleHybridStrictAffineSourceEnhancement = true;
        const auto enhancement = engine.CurrentStrictAffineSourceEnhancementDecision(true);
        const int model = RendererSettings::IsGLArtCNNAlgorithm(algorithm)
            ? RendererSettings::GetGLArtCNNModelIndex(algorithm)
            : RendererSettings::IsGLCuNNyAlgorithm(algorithm)
                ? RendererSettings::GetGLCuNNyModelIndex(algorithm) : -1;
        engine.LayerEnable = 4;
        engine.LayerConfig.uVRAMMask = engineB ? 127 : 511;
        std::vector<u8> vram((engine.LayerConfig.uVRAMMask+1)*1024);
        auto& bg = engine.LayerConfig.uBGConfig[2];
        const auto upload = [&] {
            NonStupidBitField<1024> dirty(0,1024);
            engine.BGVRAMUploadCache.FilterUnchanged(vram.data(),vram.size(),dirty);
            engine.BGVRAMUploadCache.RecordUpload(vram.data(),0,vram.size());
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D,engine.VRAMTex_BG);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,1024,engine.LayerConfig.uVRAMMask+1,
                GL_RED_INTEGER,GL_UNSIGNED_BYTE,vram.data());
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D,engine.PalTex_BG);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,256,65,GL_RGBA,
                GL_UNSIGNED_SHORT_1_5_5_5_REV,engine.UploadedBGPalette);
            engine.UploadedBGPaletteValid = true;
            glBindBuffer(GL_UNIFORM_BUFFER,engine.LayerConfigUBO);
            glBufferSubData(GL_UNIFORM_BUFFER,0,sizeof(engine.LayerConfig),&engine.LayerConfig);
            const int rows[4]{};
            engine.PrerenderDirtyLayers(4,0,rows,rows,0);
        };
        const auto readNative = [&] {
            std::vector<u8> pixels(bg.Size[0]*bg.Size[1]*4*2);
            glBindFramebuffer(GL_READ_FRAMEBUFFER,engine.BGLayerFB[2]);
            for (int channel = 0; channel < 2; ++channel)
            {
                glReadBuffer(GL_COLOR_ATTACHMENT0+channel);
                glReadPixels(0,0,bg.Size[0],bg.Size[1],GL_RGBA,GL_UNSIGNED_BYTE,
                    pixels.data()+channel*bg.Size[0]*bg.Size[1]*4);
            }
            return pixels;
        };
        const auto forcedNative = [&] {
            const auto exact = readNative();
            engine.NativeBGPrerenderTexture[2] = 0;
            const auto before = DrawArraysCalls;
            upload();
            Check(DrawArraysCalls == before+1, "lost native texture proof forces prerender");
            Check(readNative() == exact, "reused native BG color and metadata equal forced rendering");
        };
        const auto prepare = [&](StrictAffineSourceEnhancementDecision mode) {
            engine.WholeSceneTrace = {};
            Check(engine.PrepareStrictAffineEnhancedBGSources(mode,model,0,true,0,4,4) == 4,
                  "prepare enhanced tiled background");
        };
        const auto read = [&] {
            std::vector<u8> pixels(engine.EnhancedBGLayerWidth[2]*engine.EnhancedBGLayerHeight[2]*4);
            glBindFramebuffer(GL_READ_FRAMEBUFFER,engine.EnhancedBGLayerFB[2]);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glReadPixels(0,0,engine.EnhancedBGLayerWidth[2],engine.EnhancedBGLayerHeight[2],
                GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
            return pixels;
        };
        const auto forced = [&](StrictAffineSourceEnhancementDecision mode) {
            const auto cached = read();
            engine.EnhancedBGLayerSourceGeneration[2] = 0;
            PoisonScratchAfterEviction(engine);
            prepare(mode);
            Check(read() == cached,"cached background equals forced reconstruction byte for byte");
        };
        for (u32 type : {0u,1u,2u,3u})
        {
            bg = {}; bg.Type = type; bg.Size[0] = bg.Size[1] = 16;
            bg.TileOffset = vram.size()-32; bg.MapOffset = 8192;
            bg.PalOffset = type == 1 || type == 3 ? 49 : 0;
            std::fill(vram.begin(),vram.end(),0);
            std::fill(vram.end()-32,vram.end(),0x11);
            std::fill(vram.begin(),vram.begin()+128,0x11);
            if (type != 2)
                for (u32 y = 0; y < 2; ++y) for (u32 x = 0; x < 2; ++x)
                    vram[8193 + (y*(type <= 1 ? 32 : 2)+x)*2] = 0xF0;
            for (u32 i = 0; i < 256*65; ++i) engine.UploadedBGPalette[i] = i*71;
            engine.BGArtworkCache[2].Reset();
            upload();
            if (type == 2)
            {
                const auto savedPlan = engine.WholeScenePlan;
                const auto savedBrightness = renderer.MasterBrightnessB;
                const auto savedLine = renderer.LastLine;
                engine.SetWholeSceneDebugViewsActive(false);
                renderer.LastLine = 0;
                engine.WholeScenePlan.YStart = 0;
                engine.WholeScenePlan.YEnd = 192;
                renderer.MasterBrightnessB = 0x8010;
                engine.EnhancedBGLayerSourceGeneration[2] = ~0ull;
                engine.WholeSceneTrace = {};
                const auto ready = engine.PrepareStrictAffineEnhancedBGSources(
                    enhancement,model,0,true,0,4,4);
                Check(ready == (engineB ? 0u : 4u) &&
                      engine.WholeSceneTrace.StrictAffineEnhancedBGNeuralDispatches == (engineB ? 0u : 1u),
                      "full black defers only the sub LCD artwork miss");
                if (engineB)
                {
                    renderer.MasterBrightnessB = 0x800f;
                    prepare(enhancement);
                    Check(engine.WholeSceneTrace.StrictAffineEnhancedBGNeuralDispatches == 1,
                          "first visible fade step rebuilds immediately");
                    renderer.MasterBrightnessB = 0x8010;
                    renderer.LastLine = 96;
                    engine.EnhancedBGLayerSourceGeneration[2] = ~0ull;
                    prepare(enhancement);
                    Check(engine.WholeSceneTrace.StrictAffineEnhancedBGNeuralDispatches == 1,
                          "partial frame keeps the source for visible rows");
                }
                renderer.LastLine = savedLine;
                renderer.MasterBrightnessB = savedBrightness;
                engine.WholeScenePlan = savedPlan;
                engine.SetWholeSceneDebugViewsActive(true);
            }
            prepare(enhancement); forced(enhancement);
            if (type <= 1)
            {
                engine.WholeSceneTrace.StrictAffineCandidateValid = true;
                engine.WholeSceneTrace.StrictAffineSourceEnhancement =
                    StrictAffineSourceEnhancementDecision::NativeCachedAffineSources;
                int width = 0, height = 0; std::vector<u32> debug;
                Check(engine.ReadWholeSceneDebugView(WholeScene2DDebugView::StrictAffineEnhancedBG2Source,
                      width,height,debug),
                      "text BG debug product retains its own reconstruction mode independently of affine sources");
            }
            const auto generation = engine.BGLayerArtworkGeneration[2];
            const auto native = engine.BGLayerSourceGeneration[2];
            vram[32768] ^= 1;
            engine.UploadedBGPalette[250] ^= 0x8000;
            const auto beforeReuse = DrawArraysCalls;
            upload();
            Check(DrawArraysCalls == beforeReuse, "unrelated writes skip native tile prerender");
            forcedNative();
            prepare(enhancement);
            Check(engine.BGLayerSourceGeneration[2] > native &&
                  engine.BGLayerArtworkGeneration[2] == generation &&
                  engine.WholeSceneTrace.StrictAffineEnhancedBGCacheHits == 1,
                  "unrelated uploaded writes reuse artwork while retaining native provenance");
            forced(enhancement);
            const u32 index = type == 0 ? 241 : type == 2 ? 17 : 64*256+17;
            engine.UploadedBGPalette[index] ^= 0x8000;
            const auto beforePalette = DrawArraysCalls;
            upload();
            Check(DrawArraysCalls == beforePalette+1, "referenced palette change redraws native tile immediately");
            forcedNative();
            prepare(enhancement);
            Check(engine.WholeSceneTrace.StrictAffineEnhancedBGCacheMisses == 1,
                  "referenced palette high bit invalidates the enhanced background");
            forced(enhancement);
            vram.back() ^= 0x11; // includes transparency and wrap across end of VRAM
            const auto beforeTile = DrawArraysCalls;
            upload();
            Check(DrawArraysCalls == beforeTile+1, "referenced tile change redraws native layer immediately");
            forcedNative();
            prepare(enhancement);
            Check(engine.WholeSceneTrace.StrictAffineEnhancedBGCacheMisses == 1,
                  "referenced tile animation invalidates immediately");
            forced(enhancement);
            vram[8192] = 1; if (type != 2) vram[8193] ^= 0x0C;
            upload(); prepare(enhancement);
            Check(engine.WholeSceneTrace.StrictAffineEnhancedBGCacheMisses == 1,
                  "tile selection and flips invalidate immediately");
            forced(enhancement);
            // Clamp can change without a native color change or prerender.
            bg.Clamp ^= 1; prepare(enhancement);
            Check(engine.WholeSceneTrace.StrictAffineEnhancedBGCacheMisses == 1,
                  "padding wrap/clamp is part of the reconstruction contract");
            forced(enhancement);
            prepare(StrictAffineSourceEnhancementDecision::NativeCachedAffineSources);
            Check(engine.WholeSceneTrace.StrictAffineEnhancedBGCacheMisses == 1,
                  "native RGB cache cannot alias a neural source at the same dimensions");
            forced(StrictAffineSourceEnhancementDecision::NativeCachedAffineSources);
            prepare(enhancement); forced(enhancement);

            // Reuse requires ownership of the backing texture, not just equal
            // source bytes. Another layer may select the same native storage.
            const auto exactNative = readNative();
            const auto otherBG = engine.LayerConfig.uBGConfig[3];
            const auto otherTex = engine.BGLayerTex[3];
            const auto otherMeta = engine.BGLayerMetaTex[3];
            const auto otherFB = engine.BGLayerFB[3];
            engine.LayerConfig.uBGConfig[3] = bg;
            engine.LayerConfig.uBGConfig[3].TileOffset += 32;
            engine.BGLayerTex[3] = engine.BGLayerTex[2];
            engine.BGLayerMetaTex[3] = engine.BGLayerMetaTex[2];
            engine.BGLayerFB[3] = engine.BGLayerFB[2];
            engine.BGArtworkCache[3].Reset();
            glBindBuffer(GL_UNIFORM_BUFFER,engine.LayerConfigUBO);
            glBufferSubData(GL_UNIFORM_BUFFER,0,sizeof(engine.LayerConfig),&engine.LayerConfig);
            const int rows[4]{};
            engine.PrerenderDirtyLayers(8,0,rows,rows,0);
            Check(!engine.NativeBGPrerenderTexture[2], "another BG invalidates shared backing ownership");
            const auto beforeAlias = DrawArraysCalls;
            upload();
            Check(DrawArraysCalls == beforeAlias+1 && readNative() == exactNative,
                  "shared backing overwrite forces exact native restoration");
            engine.LayerConfig.uBGConfig[3] = otherBG;
            engine.BGLayerTex[3] = otherTex;
            engine.BGLayerMetaTex[3] = otherMeta;
            engine.BGLayerFB[3] = otherFB;
            engine.BGArtworkCache[3].Reset();
            engine.NativeBGPrerenderTexture[3] = 0;

            // A partial update must never publish a full native product.
            glUseProgram(engine.LayerPreShader);
            glBindBufferBase(GL_UNIFORM_BUFFER,20,engine.LayerConfigUBO);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,engine.VRAMTex_BG);
            glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D,engine.PalTex_BG);
            engine.PrerenderLayerRows(2,2,5);
            Check(!engine.NativeBGPrerenderTexture[2], "partial draw cannot publish full native reuse");
            const auto beforeFull = DrawArraysCalls;
            upload();
            Check(DrawArraysCalls == beforeFull+1 && readNative() == exactNative,
                  "full draw after partial update restores complete native product");
        }
        engine.SetWholeSceneDebugViewsActive(false);
    }
    static void SpriteArtworkCache(GLRenderer& renderer, bool engineB,
                                    RendererSettings::GLScaleAlgorithm algorithm)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        engine.WholeSceneScaleRequested = true;
        engine.WholeSceneScaleMode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        engine.WholeSceneScaleHybridStrictAffineHighRes = true;
        engine.WholeSceneScaleAlgorithm = algorithm;
        engine.AffineAlpha = RendererSettings::ResolveAffineAlphaReconstruction(
            RendererSettings::AffineAlphaReconstruction::Automatic, algorithm);
        engine.WholeSceneScaleHybridStrictAffineSourceEnhancement = true;
        engine.WholeScenePlan.SelectedPath = WholeSceneRenderPath::StrictAffineHighRes;
        const auto enhancement = engine.CurrentStrictAffineSourceEnhancementDecision(true);
        const int model = RendererSettings::IsGLArtCNNAlgorithm(algorithm)
            ? RendererSettings::GetGLArtCNNModelIndex(algorithm)
            : RendererSettings::IsGLCuNNyAlgorithm(algorithm)
                ? RendererSettings::GetGLCuNNyModelIndex(algorithm) : -1;
        engine.NumSprites = 2;
        engine.SpriteConfig.uVRAMMask = engineB ? 127 : 255;
        engine.UploadedOBJVRAM.resize((engine.SpriteConfig.uVRAMMask+1)*1024);
        engine.SpriteConfig.uRotscale[0][0] = engine.SpriteConfig.uRotscale[0][3] = 256;
        engine.SpriteConfig.uRotscale[0][1] = engine.SpriteConfig.uRotscale[0][2] = 0;
        {
            // A padded icon in a double-size OAM box sits just above an
            // unrelated panel. Palette zero is transparent even if nonblack.
            auto& icon = engine.SpriteConfig.uOAM[0];
            icon = {};
            icon.Size[0] = icon.Size[1] = 8;
            icon.BoundSize[0] = icon.BoundSize[1] = 16;
            icon.Position[0] = -5;
            icon.Position[1] = 5;
            engine.SpriteConfig.uOAM[1].Rotscale = ~0u;
            auto& pixels = engine.SpriteArtworkPixels[0];
            pixels.assign(64, 0x7fffu);
            pixels[2*8+1] = pixels[5*8+6] = 0x10000u;
            LocalizedOBJFootprint bounds;
            Check(engine.BoundAlignedSpriteArtwork(bounds) && bounds.Left==0 && bounds.Right==6 &&
                  bounds.Top==11 && bounds.Bottom==15, "affine patch must exclude transparent sprite padding");
            std::vector<u32> coverage(LocalizedArtworkCoverage::Area);
            bounds.Coverage.Rasterize(coverage.data(),LocalizedArtworkCoverage::GetPadding(true,true));
            Check(bounds.Coverage.NeedsMap() && coverage[11*256] && coverage[14*256+5] &&
                  !coverage[11*256+5] && !coverage[14*256],
                  "separate aligned sprite rows must leave the unoccupied corners clear");
            engine.SpriteConfig.uRotscale[0][1] = 1;
            Check(!engine.BoundAlignedSpriteArtwork(bounds), "transformed icons need the full patch");
            engine.SpriteConfig.uRotscale[0][1] = 0;
            pixels.clear();
            Check(!engine.BoundAlignedSpriteArtwork(bounds), "missing artwork must not authorize a tight patch");
        }
        const auto upload = [&](bool verifyArtwork = true) {
            ++engine.SpriteSourceGeneration;
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, engine.VRAMTex_OBJ);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,1024,engine.SpriteConfig.uVRAMMask+1,
                GL_RED_INTEGER,GL_UNSIGNED_BYTE,engine.UploadedOBJVRAM.data());
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, engine.PalTex_OBJ);
            glTexSubImage2D(GL_TEXTURE_2D,0,0,0,256,17,GL_RGBA,
                GL_UNSIGNED_SHORT_1_5_5_5_REV,engine.UploadedOBJPalette);
            glBindBuffer(GL_UNIFORM_BUFFER,engine.SpriteConfigUBO);
            glBufferSubData(GL_UNIFORM_BUFFER,0,sizeof(engine.SpriteConfig),&engine.SpriteConfig);
            engine.PrerenderSprites();
            if (!verifyArtwork) return;
            glBindFramebuffer(GL_READ_FRAMEBUFFER,engine.SpriteFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            for (int slot = 0; slot < 2; ++slot)
            {
                const auto& source = engine.SpriteConfig.uOAM[slot];
                const auto& native = engine.SpriteArtworkPixels[slot];
                std::vector<unsigned char> pixels(source.Size[0]*source.Size[1]*4);
                glReadPixels(slot*64,0,source.Size[0],source.Size[1],GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
                Check(native.size()*4 == pixels.size(), "native sprite dependency image has the shader's dimensions");
                // Recover the exact DS 6-bit channel codes. The driver's
                // RGB5_A1 fetch and RGBA8 store can quantize the intermediate
                // float differently from a CPU float-to-byte calculation.
                const auto channel = [](u32 value) { return (value*63+127)/255; };
                for (size_t p = 0; p < native.size(); ++p)
                {
                    const u32 color = native[p];
                    const u32 r = (color&31)*2;
                    const u32 g = ((color>>5)&31)*2 + (source.Type == 2 ? 0 : (color>>15)&1);
                    const u32 b = ((color>>10)&31)*2;
                    const bool matches = channel(pixels[p*4]) == r && channel(pixels[p*4+1]) == g && channel(pixels[p*4+2]) == b &&
                          pixels[p*4+3] == ((source.Type == 2 ? color&(1u<<15) : color&(1u<<16)) ? 255 : 0);
                    Check(matches,
                          "exact dependency pixels match native SpritePreShader output, including transparency and green high bit");
                }
            }
        };
        const auto prepare = [&] {
            engine.WholeSceneTrace = {};
            Check(engine.PrepareStrictAffineEnhancedOBJSources(enhancement,model), "prepare enhanced sprite sources");
        };
        const auto read = [&] {
            std::array<unsigned char,2*64*32*4> pixels{};
            glBindFramebuffer(GL_READ_FRAMEBUFFER,engine.EnhancedSpriteFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            for (int slot = 0; slot < 2; ++slot)
            {
                const int width = engine.EnhancedOBJSourceRegions[slot][2] ? 64 : 32;
                glReadPixels(slot*128,0,width,32,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data()+slot*64*32*4);
            }
            return pixels;
        };
        const auto checkForcedRebuild = [&] {
            const auto reused = read();
            engine.InvalidateEnhancedOBJSources();
            PoisonScratchAfterEviction(engine);
            prepare();
            Check(read() == reused, "reused sprite pixels exactly match forced reconstruction of current artwork");
        };
        for (int variant = 0; variant < 5; ++variant)
        {
            const u32 type = variant == 0 ? 0 : variant == 4 ? 2 : 1;
            const u32 palette = type == 0 ? 32 : variant == 1 ? 0 : variant == 2 ? 1 : 16;
            engine.SetWholeSceneScaleHybridStrictAffineConnectedSources(false);
            std::fill(engine.UploadedOBJVRAM.begin(),engine.UploadedOBJVRAM.end(),type == 2 ? 0x91 : 0x11);
            for (int p = 0; p < 256*17; ++p) engine.UploadedOBJPalette[p] = (p*71) & 0xFFFF;
            const u32 mask = (engine.SpriteConfig.uVRAMMask<<10)|1023;
            for (int slot = 0; slot < 2; ++slot)
            {
                auto& source = engine.SpriteConfig.uOAM[slot];
                source = {};
                source.Type = type; source.Size[0] = source.Size[1] = 16;
                source.BoundSize[0] = source.BoundSize[1] = 16;
                source.TileStride = type == 0 ? 128 : 256;
                source.TileOffset = slot ? 8192 : type == 2 ? mask-31 : 0;
                source.PalOffset = palette;
                source.Position[0] = slot*16;
                engine.SpriteOAMIndex[slot] = slot;
            }
            upload(); prepare();
            const auto original = read();
            engine.WholeSceneTrace = {};
            Check(engine.PrepareStrictAffineEnhancedOBJSources(
                    StrictAffineSourceEnhancementDecision::NativeCachedAffineSources,-1) &&
                  engine.WholeSceneTrace.StrictAffineEnhancedOBJCacheMisses == 2,
                  "native RGB mode cannot reuse a neural/scaler reconstruction of the same artwork");
            prepare();
            Check(engine.WholeSceneTrace.StrictAffineEnhancedOBJCacheMisses == 2 && read() == original,
                  "restoring the scaler rebuilds its own source mode with exact original pixels");
            const auto key0 = engine.BuildEnhancedOBJSourceKey(0,enhancement);
            const auto key1 = engine.BuildEnhancedOBJSourceKey(1,enhancement);
            engine.UploadedOBJVRAM[mask/2] ^= 0xFF;
            engine.UploadedOBJPalette[type == 1 ? palette*256+200 : 47] ^= 0xFFFF;
            upload(); prepare();
            Check(engine.BuildEnhancedOBJSourceKey(0,enhancement) == key0 &&
                  engine.BuildEnhancedOBJSourceKey(1,enhancement) == key1 &&
                  engine.WholeSceneTrace.StrictAffineEnhancedOBJCacheHits == 2,
                  "unrelated writes and unused palette colours retain exact artwork cache hits");
            Check(read() == original, "unrelated writes preserve displayed sprite pixels");
            engine.UploadedOBJVRAM[engine.SpriteConfig.uOAM[0].TileOffset] ^= 0xFF;
            upload(); prepare();
            Check(!(engine.BuildEnhancedOBJSourceKey(0,enhancement) == key0) &&
                  engine.BuildEnhancedOBJSourceKey(1,enhancement) == key1 &&
                  engine.WholeSceneTrace.StrictAffineEnhancedOBJCacheMisses == 1,
                  "changed source bytes invalidate their own sprite, including VRAM wrap");
            Check(read() != original, "visible source animation changes the enhanced pixels immediately");
            checkForcedRebuild();
            const auto beforePalette = engine.BuildEnhancedOBJSourceKey(1,enhancement);
            const u32 paletteIndex = type == 0 ? 33 : palette*256+0x11;
            engine.UploadedOBJPalette[paletteIndex] ^= 0x8000;
            upload(); prepare();
            Check((engine.BuildEnhancedOBJSourceKey(1,enhancement) == beforePalette) == (type == 2),
                  "referenced palette changes invalidate indexed art; bitmap art ignores palettes");
            checkForcedRebuild();
            const auto beforeMotion = engine.BuildEnhancedOBJSourceKey(1,enhancement);
            engine.SpriteConfig.uOAM[1].Position[0] += 3;
            engine.SpriteConfig.uRotscale[0][0] = 251;
            upload(); prepare();
            Check(engine.BuildEnhancedOBJSourceKey(1,enhancement) == beforeMotion &&
                  engine.WholeSceneTrace.StrictAffineEnhancedOBJCacheHits == 2,
                  "position and affine matrix changes reuse source reconstruction");
            checkForcedRebuild();
        }
        engine.SpriteConfig.uRotscale[0][0] = 256;
        for (int slot = 0; slot < 2; ++slot)
        {
            auto& source = engine.SpriteConfig.uOAM[slot];
            source.Type = 0; source.TileOffset = slot*64; source.TileStride = 128;
            source.PalOffset = 0; source.Position[0] = slot*16;
        }
        engine.SetWholeSceneScaleHybridStrictAffineConnectedSources(true);
        upload(); prepare();
        Check(engine.ConnectedOBJSourceHashes[0] != 0, "test exercises a connected sprite pair");
        const auto pairKey = engine.BuildEnhancedOBJSourceKey(0,enhancement);
        engine.UploadedOBJVRAM[64] ^= 0xFF;
        upload();
        Check(!(engine.BuildEnhancedOBJSourceKey(0,enhancement) == pairKey),
              "connected key notices changed partner before pair preparation runs again");
        prepare();
        Check(!(engine.BuildEnhancedOBJSourceKey(0,enhancement) == pairKey) &&
              engine.WholeSceneTrace.StrictAffineEnhancedOBJNeuralDispatches == 1 &&
              engine.WholeSceneTrace.StrictAffineEnhancedOBJCacheMisses == 2,
              "non-root artwork change invalidates the connected pair atomically");
        checkForcedRebuild();
        engine.SetWholeSceneScaleHybridStrictAffineConnectedSources(false);
        // Concentric assemblies cache a union: every member's artwork must
        // participate, not just the root whose metadata supplies the key.
        engine.DispCnt = 0;
        engine.CompositorConfig.uBlendEffect = 0;
        for (auto& row : engine.ScanlineConfig.uScanline)
        { row.WinRegs = 0xFFFFFFFFu; row.BlendEffect = 0; }
        engine.SpriteConfig.uOAM[1].Position[0] = 0;
        upload(); prepare();
        const auto assemble = [&] {
            u32 mask[4] = {~0u,~0u,~0u,~0u};
            int assemblySlots[128];
            engine.WholeSceneExecutionTrace.OrderedOpaqueAssemblyRebuildCount = 0;
            Check(engine.PrepareOpaqueOBJAssemblies(mask,assemblySlots,0,192) && assemblySlots[1] == 0,
                  "test exercises a concentric assembly with sprite 1 as root");
            std::array<unsigned char,32*32*4> pixels{};
            glBindFramebuffer(GL_READ_FRAMEBUFFER,engine.OpaqueOBJAssemblyFB);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glReadPixels(0,0,32,32,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
            return pixels;
        };
        const auto assemblyPixels = assemble();
        const auto assemblyKey = engine.OpaqueOBJAssemblyKeys[0];
        const auto rootGeneration = engine.SpriteArtworkGeneration[1];
        engine.UploadedOBJVRAM[0] ^= 0xFF;
        upload(); prepare();
        const auto changedAssemblyPixels = assemble();
        Check(engine.SpriteArtworkGeneration[1] == rootGeneration &&
              !(engine.OpaqueOBJAssemblyKeys[0] == assemblyKey) &&
              engine.WholeSceneExecutionTrace.OrderedOpaqueAssemblyRebuildCount == 1,
              "non-root artwork change invalidates its assembly without changing root artwork");
        Check(changedAssemblyPixels != assemblyPixels, "assembly animation updates visible artwork immediately");
        engine.OpaqueOBJAssemblyValid[0] = false;
        Check(assemble() == changedAssemblyPixels, "assembly cache matches a forced reconstruction");
        // Compare native decoding against the actual shader with varied bytes,
        // transparency, all legal extents and tile/bitmap address wrap.
        for (size_t p = 0; p < engine.UploadedOBJVRAM.size(); ++p)
            engine.UploadedOBJVRAM[p] = (p*73+(p>>3)) & 255;
        for (u32 type : {0u,1u,2u}) for (int extent : {8,16,32,64})
        {
            for (int slot = 0; slot < 2; ++slot)
            {
                auto& source = engine.SpriteConfig.uOAM[slot];
                source.Type = type; source.Size[0] = source.Size[1] = extent;
                source.TileOffset = slot ? 8192 : (engine.SpriteConfig.uVRAMMask<<10)+992;
                source.TileStride = type == 2 ? 256 : 1024;
                source.PalOffset = type == 0 ? 240 : 16;
            }
            upload(); // verifies every native pixel against SpritePreShader
        }
        const auto oldGeneration = engine.SpriteArtworkGeneration[0];
        const auto oldPixel = engine.SpriteArtworkPixels[0][0];
        RendererSettings::WholeScene2DScaleSettings settings{};
        settings.Enabled = true;
        settings.Algorithm = algorithm;
        settings.HybridStrictAffineHighRes = true;
        settings.HybridStrictAffineSourceEnhancement = true;
        settings.Mode = RendererSettings::WholeScene2DScaleMode::FinalNativeUpscale;
        engine.SetRenderSettings(engine.ScaleFactor, settings);
        engine.UploadedOBJVRAM[engine.SpriteConfig.uOAM[0].TileOffset] ^= 1;
        upload(false);
        Check(engine.SpriteArtworkGeneration[0] == oldGeneration && engine.SpriteArtworkPixels[0][0] == oldPixel,
              "postprocessing skips changed artwork even with improved rotation enabled");
        settings.Mode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        settings.HybridStrictAffineHighRes = false;
        engine.SetRenderSettings(engine.ScaleFactor, settings);
        engine.PrerenderSprites();
        Check(engine.SpriteArtworkGeneration[0] == oldGeneration,
              "Hybrid with improved rotation off skips changed artwork");
        settings.HybridStrictAffineHighRes = true;
        engine.SetRenderSettings(engine.ScaleFactor, settings);
        Check(engine.SpriteArtworkGeneration[0] > oldGeneration && engine.SpriteArtworkPixels[0][0] == (oldPixel ^ 1),
              "enabling improved rotation refreshes changed artwork before another guest redraw");
        const auto refreshed = engine.SpriteArtworkGeneration[0];
        settings.Enabled = false;
        engine.SetRenderSettings(engine.ScaleFactor, settings);
        settings.Enabled = true;
        engine.SetRenderSettings(engine.ScaleFactor, settings);
        Check(engine.SpriteArtworkGeneration[0] == refreshed, "unchanged artwork survives the settings round trip");
    }
    static void HistoricalBGPreparation(GLRenderer& renderer, bool engineB,
                                        RendererSettings::GLScaleAlgorithm algorithm)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        engine.WholeSceneScaleHybridStrictAffineHighRes = true;
        engine.WholeSceneScaleMode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        engine.WholeSceneScaleAlgorithm = algorithm;
        engine.AffineAlpha = RendererSettings::ResolveAffineAlphaReconstruction(
            RendererSettings::AffineAlphaReconstruction::Automatic, algorithm);
        engine.WholeSceneScaleHybridStrictAffineSourceEnhancement = true;
        engine.WholeSceneScaleHybridStrictAffineTopTextBG = true;
        const auto enhancement = engine.CurrentStrictAffineSourceEnhancementDecision(true);
        const int model = RendererSettings::IsGLArtCNNAlgorithm(algorithm)
            ? RendererSettings::GetGLArtCNNModelIndex(algorithm)
            : RendererSettings::IsGLCuNNyAlgorithm(algorithm)
                ? RendererSettings::GetGLCuNNyModelIndex(algorithm) : -1;
        engine.LayerEnable = 4;
        auto& bg = engine.LayerConfig.uBGConfig[2];
        bg.Type = 0; bg.Size[0] = bg.Size[1] = 16; bg.Clamp = 1;
        for (auto& row : engine.ScanlineConfig.uScanline)
        {
            for (auto& priority : row.BGPrio) priority = 0xFFFFFFFFu;
            row.BGPrio[2] = 0;
        }
        const GLfloat red[] = {1,0,0,1}, green[] = {0,1,0,1}, blue[] = {0,0,1,1};
        std::array<unsigned char,32*32*4> referenceEnhanced{};
        const auto fill = [&](const GLfloat* color, const GLfloat* meta) {
            glDisable(GL_SCISSOR_TEST);
            glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,engine.BGLayerFB[2]);
            const GLenum outputs[] = {GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};
            glDrawBuffers(2,outputs);
            glClearBufferfv(GL_COLOR,0,color); glClearBufferfv(GL_COLOR,1,meta);
        };
        // Exercise rejected and still-supported frames on the actual GL path.
        // A stale enhanced copy from the preceding frame must never look ready.
        for (int scenario = 0; scenario < 9; ++scenario)
        {
            engine.ResetWholeSceneNativeProductTracking();
            engine.WholeSceneCurrentUpdateDebugTrace = {};
            auto& trace = engine.WholeSceneCurrentUpdateDebugTrace;
            switch (scenario)
            {
            case 0: trace.StateDirtyReasonMask = 1u<<8; break; // parent partial render (Joker)
            case 1: trace.StateDirtyMiscDiffMask = 1u<<6; break;
            case 2: trace.StateDirtyDispCntDiff = 1u<<3; break;
            case 3: trace.StateDirtyBGCntDiff[2] = 1; break;
            case 4: trace.StateDirtyReasonMask = 1u<<31; break; // unknown changes fail closed
            case 5: break; // next clean frame can still need historical data
            case 6: // allowed layer-enable and blend transitions
                trace.StateDirtyDispCntDiff = 0x1F00;
                trace.StateDirtyReasonMask = (1u<<2)|(1u<<7);
                trace.StateDirtyMiscDiffMask = 0x3C;
                break;
            case 7: // allowed changes cannot undo an accumulated rejection
                trace.StateDirtyReasonMask = (1u<<8)|(1u<<2)|(1u<<7);
                break;
            case 8: bg.Type = 2; break; // cold owning affine BGs retain eager preparation
            }
            fill(red,green);
            ++engine.BGLayerSourceGeneration[2];
            ++engine.BGLayerArtworkGeneration[2];
            if (scenario == 5)
                Check(engine.PrepareStrictAffineEnhancedBGSources(
                    enhancement,model,0,false,0,4,4) == 4, "prepare a reusable enhanced source");
            const auto oldEnhancedGeneration = engine.EnhancedBGLayerSourceGeneration[2];
            engine.PreserveDeferredStrictAffineHistoricalSourceEpoch(64,4,0,0,4,0);
            auto& epoch = engine.DeferredStrictAffineHistoricalSourceEpochs[0];
            Check(epoch.Valid && epoch.NativeBGMask == 4 && epoch.YEnd == 64,
                  "historical native source/provenance survives early enhancement rejection");
            Check(epoch.EnhancedBGMask == (scenario == 5 || scenario == 8 ? 4u : 0u),
                  "tile cache hits and owning affine sources are prepared at the historical boundary");
            Check(scenario == 8 ? engine.EnhancedBGLayerSourceGeneration[2] == engine.BGLayerArtworkGeneration[2]
                                : engine.EnhancedBGLayerSourceGeneration[2] == oldEnhancedGeneration,
                  "only an owning affine source may eagerly reconstruct a cache miss");
            fill(blue,red); // later palette/source contents must not replace the snapshot
            if (scenario == 6)
            {
                Check(engine.PrepareDeferredStrictAffineHistoricalEnhancedBGs(
                    0, 0, epoch.EnhancedBGMask, 4, enhancement, model),
                    "selected historical source is reconstructed on demand");
                Check(epoch.EnhancedBGMask == 4 &&
                      engine.EnhancedBGLayerSourceGeneration[2] == oldEnhancedGeneration,
                      "on-demand reconstruction publishes only the historical product");
            }
            if (scenario == 5 || scenario == 6 || scenario == 8)
            {
                std::array<unsigned char,32*32*4> pixels{};
                glBindFramebuffer(GL_READ_FRAMEBUFFER,engine.DeferredStrictAffineHistoricalEnhancedBGLayerFB[0][2]);
                glReadBuffer(GL_COLOR_ATTACHMENT0);
                glReadPixels(0,0,32,32,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
                if (scenario == 5) referenceEnhanced = pixels;
                else Check(pixels == referenceEnhanced,
                    "late reconstruction uses frozen red pixels, not the new blue source, with exact cached-image parity");
            }
            for (int attachment = 0; attachment < 2; ++attachment)
            {
                std::array<unsigned char,16*16*4> pixels{};
                glBindTexture(GL_TEXTURE_2D, attachment == 0
                    ? engine.DeferredStrictAffineHistoricalBGLayerTex[0][2]
                    : engine.DeferredStrictAffineHistoricalBGLayerMetaTex[0][2]);
                glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
                for (int p = 0; p < 16*16; ++p)
                    Check(pixels[p*4] == (attachment ? 0 : 255) &&
                          pixels[p*4+1] == (attachment ? 255 : 0) &&
                          pixels[p*4+2] == 0 && pixels[p*4+3] == 255,
                          "historical colors and ownership metadata remain frozen after a source mutation");
            }
        }

        // Reuse a slot after a height-only and a width-only change. The two
        // attachments have different contents, including nontrivial alpha.
        for (auto size : {std::pair{16,8}, std::pair{8,8}, std::pair{8,16}, std::pair{16,16}})
        {
            const auto [width,height] = size;
            const GLfloat meta[] = {0,1,1,0};
            fill(blue,meta);
            Check(engine.CopyHistoricalBGLayer(0,2,width,height), "resize native BG snapshot");
            fill(red,green);
            for (int i=0;i<2;++i)
            {
                glBindTexture(GL_TEXTURE_2D, i == 0
                    ? engine.DeferredStrictAffineHistoricalBGLayerTex[0][2]
                    : engine.DeferredStrictAffineHistoricalBGLayerMetaTex[0][2]);
                GLint w=0,h=0;
                glGetTexLevelParameteriv(GL_TEXTURE_2D,0,GL_TEXTURE_WIDTH,&w);
                glGetTexLevelParameteriv(GL_TEXTURE_2D,0,GL_TEXTURE_HEIGHT,&h);
                Check(w==width && h==height, "both historical attachments follow the source dimensions");
                if (w!=width || h!=height) continue;
                std::array<unsigned char,16*16*4> pixels{};
                glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels.data());
                for (int p=0;p<width*height;++p)
                    Check(pixels[p*4]==0 && pixels[p*4+1]==(i ? 255 : 0) &&
                          pixels[p*4+2]==255 && pixels[p*4+3]==(i ? 0 : 255),
                          "resized snapshots keep color and transparent metadata separate");
            }
        }
        Check(glGetError()==GL_NO_ERROR, "direct historical background copies");

        // Adjacent bands have different colors, but all use the same scaled
        // texture slot. Revisiting a band must use its own frozen native copy.
        engine.ResetWholeSceneNativeProductTracking();
        engine.WholeSceneCurrentUpdateDebugTrace = {};
        bg.Type = 0;
        constexpr int limit = DeferredScanlineStrictAffineInputs::MaxHistoricalSourceEpochs;
        for (int i = 0; i < limit; ++i)
        {
            fill(i % 2 == 0 ? red : blue, green);
            ++engine.BGLayerSourceGeneration[2];
            ++engine.BGLayerArtworkGeneration[2];
            engine.PreserveDeferredStrictAffineHistoricalSourceEpoch(i + 1, 4, 0, 4, 0, 0);
        }
        Check(engine.DeferredStrictAffineHistoricalSourceEpochCount == limit,
              "small tile backgrounds retain the entire sequence of scanline bands");
        const int scratchSlot = engine.CachedHistoricalEpochs;
        for (int i : {limit - 2, limit - 1, limit - 2})
        {
            u32 enhancedMask = 0;
            Check(engine.PrepareDeferredStrictAffineHistoricalEnhancedBGs(
                      i, scratchSlot, enhancedMask, 4, enhancement, model) && enhancedMask == 4,
                  "reconstruct each band from its own native version");
            std::array<unsigned char,32*32*4> pixels{};
            glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.DeferredStrictAffineHistoricalEnhancedBGLayerFB[scratchSlot][2]);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glReadPixels(0, 0, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            Check((pixels == referenceEnhanced) == (i % 2 == 0),
                  "the shared texture follows the selected background version");
        }
        engine.PreserveDeferredStrictAffineHistoricalSourceEpoch(limit + 1, 4, 0, 4, 0, 0);
        Check(engine.DeferredStrictAffineHistoricalSourceEpochOverflow,
              "an additional band beyond capacity rejects the frame");
    }
    static void HistoricalTextStrips(GLRenderer& renderer, bool engineB,
                                     RendererSettings::GLScaleAlgorithm algorithm, int scale)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        using Batch = GLRenderer2D::HistoricalTextBatch;
        const auto art = ChooseStrictAffineSourceEnhancement(true, true, algorithm);
        const int model = RendererSettings::IsGLArtCNNAlgorithm(algorithm)
            ? RendererSettings::GetGLArtCNNModelIndex(algorithm) : -1;
        engine.SetScaleFactor(scale);
        engine.ResetWholeSceneNativeProductTracking();
        engine.WholeSceneScaleAlgorithm = algorithm;
        engine.AffineAlpha = RendererSettings::ResolveAffineAlphaReconstruction(
            RendererSettings::AffineAlphaReconstruction::Automatic, algorithm);
        auto& bg = engine.LayerConfig.uBGConfig[1];
        bg.Type = 0; bg.Clamp = 0; bg.Size[0] = bg.Size[1] = 256;
        auto& epochs = engine.DeferredStrictAffineHistoricalSourceEpochs;
        engine.DeferredStrictAffineHistoricalSourceEpochCount = 3;
        epochs[0].NativeBGMask = epochs[0].EnhancedBGMask = 2;
        epochs[0].YEnd = 70;

        // Two dissimilar adjacent versions use the same scrolled row. Each
        // needs its own native neighbouring alpha and metadata as well as RGB.
        constexpr int src = 93;
        for (int i = 0; i < 2; ++i)
        {
            auto& epoch = epochs[i + 1];
            epoch.YStart = 70 + i;
            epoch.YEnd = 71 + i;
            epoch.NativeBGMask = 2;
            auto& row = engine.ScanlineConfig.uScanline[70 + i];
            row.BGOffset[1][1] = src + 256;
            row.BGMosaicEnable[1] = 0;
            Check(engine.CopyHistoricalBGLayer(i + 1, 1, 256, 256), "allocate historical text inputs");
            std::vector<u8> pixels(256 * 256 * 4);
            for (int n = 0; n < 256 * 256; ++n)
            {
                pixels[4*n + i] = 255;
                pixels[4*n + 2] = u8(n);
                pixels[4*n + 3] = ((n / 256 + i) & 1) ? 255 : 0;
            }
            glBindTexture(GL_TEXTURE_2D, engine.DeferredStrictAffineHistoricalBGLayerTex[i + 1][1]);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            std::fill(pixels.begin(), pixels.end(), u8(81 + i));
            glBindTexture(GL_TEXTURE_2D, engine.DeferredStrictAffineHistoricalBGLayerMetaTex[i + 1][1]);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        }
        auto rejects = [&] {
            Batch test;
            return !engine.PrepareHistoricalTextBatch(2, art, model, test);
        };
        auto& last = engine.ScanlineConfig.uScanline[71];
        last.BGMosaicEnable[1] = 1;
        Check(rejects(), "mosaic leaves a single row on the original path");
        last.BGMosaicEnable[1] = 0;
        last.BGOffset[1][1] = 2;
        Check(rejects(), "never pack an incomplete filter neighbourhood");
        last.BGOffset[1][1] = src + 256;
        epochs[2].NativeBGMask = 3;
        Check(rejects(), "unrelated changed layers cannot be replaced by live textures");
        epochs[2].NativeBGMask = 2;
        Batch batch;
        Check(engine.PrepareHistoricalTextBatch(2, art, model, batch) && batch.First == 1 &&
              batch.Layer == 1 && batch.Count == 2, "combine two cold versions after a cached prefix");
        const int slot = engine.CachedHistoricalEpochs;
        auto readRow = [&](int y) {
            const int sourceScale = CachedArtworkSourceScale(scale);
            const int width = 256 * sourceScale;
            std::vector<u16> pixels(width * sourceScale * 4);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, engine.DeferredStrictAffineHistoricalEnhancedBGLayerFB[slot][1]);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glReadPixels(0, y * sourceScale, width, sourceScale, GL_RGBA, GL_HALF_FLOAT, pixels.data());
            return pixels;
        };
        const auto a = readRow(TextBGHistory::Centre(0));
        const auto b = readRow(TextBGHistory::Centre(1));
        Check(a != b, "different frozen versions survive packing");
        std::vector<u8> meta(256 * 256 * 4);
        glBindTexture(GL_TEXTURE_2D, engine.HistoricalTextStripTex[1]);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, meta.data());
        for (int i = 0; i < 2; ++i)
        {
            const auto start = meta.begin() + i * TextBGHistory::Strip * 256 * 4;
            Check(std::all_of(start, start + TextBGHistory::Strip * 256 * 4,
                [i](u8 value) { return value == 81 + i; }), "the whole strip has its own ownership metadata");
            u32 mask = 0;
            Check(engine.PrepareDeferredStrictAffineHistoricalEnhancedBGs(i + 1, slot, mask, 2, art, model) &&
                  readRow(src) == (i ? b : a), "packed text output matches the full map at half-float precision");
        }
        Check(last.BGOffset[1][1] == src + 256 && !epochs[1].EnhancedBGMask && !epochs[2].EnhancedBGMask,
              "packing never publishes a partial map or changes the emulated scroll");
        Check(engine.ScreenWork.Ensure(256, 192, renderer.MaxTextureSize()), "allocate independent screen workspace");
        const auto allocations = TextureStorageCalls;
        Batch next;
        Check(engine.PrepareHistoricalTextBatch(2, art, model, next) &&
              engine.ScreenWork.Ensure(256, 192, renderer.MaxTextureSize()) && TextureStorageCalls == allocations,
              "alternating screen and historical artwork retains both workspaces");
        Check(glGetError() == GL_NO_ERROR, "historical text strip GL operations");
        engine.ResetWholeSceneNativeProductTracking();
        engine.SetScaleFactor(2);
    }
    static void TightBGUploads(GLRenderer& renderer, bool engineB)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        u8* vram = nullptr; u32 mask = 0;
        engine.GPU2D.GetBGVRAM(vram,mask);
        const u32 size = mask+1, blocks = size/512;
        for (u32 i = 0; i < size; ++i) vram[i] = static_cast<u8>(i*71+(i>>9));
        engine.BGVRAMUploadCache.Reset();
        NonStupidBitField<1024> all(0,1024);
        engine.BGVRAMUploadCache.FilterUnchanged(vram,size,all);
        glActiveTexture(GL_TEXTURE0);
        engine.UploadBGVRAM(all,0);
        const auto readExact = [&] {
            std::vector<u8> gpu(size);
            glBindTexture(GL_TEXTURE_2D,engine.VRAMTex_BG);
            glGetTexImage(GL_TEXTURE_2D,0,GL_RED_INTEGER,GL_UNSIGNED_BYTE,gpu.data());
            Check(std::memcmp(gpu.data(),vram,size) == 0, "tight BG uploads preserve every VRAM byte");
            Check(engine.BGVRAMUploadCache.UploadedBytes() == gpu, "uploaded byte mirror matches real GL texture");
        };
        readExact();
        const auto update = [&](std::initializer_list<u32> changed,
                                std::initializer_list<UploadRectangle> expected) {
            NonStupidBitField<1024> dirty;
            for (u32 bit : changed) { vram[bit*512+17] ^= 0x55; dirty[bit] = true; }
            VRAMUploads.clear(); CollectVRAMUploads = true;
            engine.UploadBGVRAM(dirty,13);
            CollectVRAMUploads = false;
            Check(VRAMUploads.size() == expected.size(), "tight BG upload run count");
            size_t index = 0;
            for (const auto& rectangle : expected)
            {
                const auto& actual = VRAMUploads[index++];
                Check(actual.Y == rectangle.Y && actual.Width == rectangle.Width && actual.Height == rectangle.Height,
                      "tight BG upload rectangle");
            }
            readExact();
        };
        update({3},{{1,1024,1}});                     // Odd half of a row.
        update({0,1},{{0,1024,1}});                   // Both halves share a transfer.
        update({62,63,64,65},{{31,1024,2}});          // Cross old 32 KiB boundary.
        update({0,80,blocks-1},{{0,1024,41},{static_cast<GLint>(blocks/2-1),1024,1}});
        // Sparse dirty rows retain one transfer per old contiguous-word run.
        update({0,4,8,12,16,20,24,28,32,36,40,44,48,52,56,60},{{0,1024,31}});
        update({},{});
        Check(glGetError() == GL_NO_ERROR, "tight BG upload GL state");
    }

    static void DeferredTextWrites(GLRenderer& renderer, bool engineB, RendererSettings::GLScaleAlgorithm algorithm)
    {
        renderer.Reset();
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        auto& gpu = engine.GPU;
        auto& regs = engine.GPU2D;
        engine.WholeSceneScaleRequested = true;
        engine.WholeSceneScaleMode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
        engine.WholeSceneScaleAlgorithm = algorithm;
        engine.AffineAlpha = RendererSettings::ResolveAffineAlphaReconstruction(
            RendererSettings::AffineAlphaReconstruction::Automatic, algorithm);
        const int margin = TextBGFilterMargin(algorithm, engine.AffineAlpha, CachedArtworkSourceScale(engine.ScaleFactor));
        engine.WholeSceneScaleHybridStrictAffineHighRes = true;
        engine.WholeSceneScaleHybridStrictAffineTopTextBG = true;
        engine.WholeSceneScaleHybridStrictAffineMaskedOBJMLAA = false;
        renderer.NeedPartialRender = false;
        gpu.ScreensEnabled = regs.Enabled = true;
        gpu.CaptureEnable = false;
        gpu.PaletteDirty = 0;
        regs.ForcedBlank = 0;
        regs.DispCnt = (1u<<16) | (1u<<8);
        regs.LayerEnable = 1;
        regs.BGCnt[0] = 4; // Map at zero, 4-bit tiles at 0x4000.
        regs.BGXPos[0] = regs.BGYPos[0] = 0;
        const u32 bank = engineB ? 2 : 0;
        if (engineB) gpu.MapVRAM_CD(2,0x84);
        else gpu.MapVRAM_AB(0,0x81);
        std::memset(gpu.VRAM[bank],0,128*1024);
        gpu.VRAM[bank][15*64] = 1; // Tile 1 first appears at source row 120.
        gpu.VRAMDirty[bank].SetRange(0,256);
        const auto line = [&](u32 y) {
            gpu.VCount = y;
            engine.UpdateAndRender(y);
        };
        line(0);
        constexpr u32 address = 0x4020;
        const auto& mirror = engine.BGVRAMUploadCache.UploadedBytes();
        const auto write = [&](u8 value) {
            gpu.VRAM[bank][address] = value;
            gpu.VRAMDirty[bank][address/512] = true;
        };
        write(0x11);
        line(1);
        Check(engine.JoinedTextBGRows && engine.PendingTextBGWrites && mirror[address]==0, "off-band tile must not replace the live upload");
        write(0);
        line(2);
        Check(!engine.PendingTextBGWrites && mirror[address]==0, "restored tile cancels pending upload");
        write(0x22);
        line(3);
        regs.BGYPos[0] = 120 - margin - 5;
        line(4);
        Check(engine.PendingTextBGWrites && mirror[address]==0, "pending tile remains outside the filter");
        line(5);
        Check(!engine.PendingTextBGWrites && mirror[address]==0x22, "scroll into range without another write");
        write(0x33);
        line(6);
        Check(!engine.PendingTextBGWrites && mirror[address]==0x33, "in-band writes stay immediate");
        // Joining BG rows must not promote the last sprite table over
        // earlier bands. Unchanged OAM retains the full-frame route.
        engine.OBJEnable = true;
        engine.LayerEnable |= 16;
        engine.WholeSceneFullFrameFinalizerUnsafeFrame = false;
        engine.StrictAffineHighResolutionGeometryRequired = false;
        const auto reason = [&] {
            return engine.BuildWholeSceneScaleCandidateInputs(0, 192, {}, 0).StrictAffineBlockReason;
        };
        engine.SpriteBandCount = 1;
        engine.SpriteBands[0].End = 60;
        Check(reason() == StrictAffineHighResBlockReason::IncompleteRange, "joined rows preserve sprite bands");
        engine.SpriteBandCount = 0;
        Check(reason() != StrictAffineHighResBlockReason::IncompleteRange, "unchanged sprites keep full-frame eligibility");
        line(0);
        Check(!engine.JoinedTextBGRows, "joined text state is frame local");
        Check(glGetError()==GL_NO_ERROR, "deferred text upload GL state");
    }

    static void ExtendedBitmapVRAMRanges(GLRenderer& renderer, bool engineB)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        auto& regs = engine.GPU2D;
        const u32 savedDispCnt = regs.DispCnt;
        const u16 savedBG3Cnt = regs.BGCnt[3];
        regs.DispCnt = (1u << 16) | (1u << 11) | 3;
        constexpr u32 indexedBytes[] = {0x4000, 0x10000, 0x20000, 0x40000};
        for (unsigned size = 0; size < 4; ++size)
        {
            for (bool directColor : {false, true})
            {
                regs.BGCnt[3] = (size << 14) | (1u << 8) | (1u << 7) | (directColor ? 4 : 0);
                engine.UpdateLayerConfig();
                const auto& range = engine.BGVRAMRange[3];
                Check(range[2] == 0x4000, "bitmap dirty range starts at the selected map base");
                Check(range[3] == indexedBytes[size] * (directColor ? 2 : 1),
                      "bitmap dirty range covers the full source in bytes");
            }
        }
        regs.DispCnt = savedDispCnt;
        regs.BGCnt[3] = savedBG3Cnt;
        engine.UpdateLayerConfig();
    }
    static void TextureScalePrograms(bool compute)
    {
        using RGB = RendererSettings::GLScaleAlgorithm;
        using TA = RendererSettings::TextureAlpha;
        TexcacheOpenGLLoader loader(compute);
        const std::vector<u32> pixels(16 * 16, 0xff00ffff);
        const auto direct = [&](RGB rgb, TA alpha, size_t added) {
            loader.SetScalingAlgorithm(rgb);
            loader.SetAlpha(alpha);
            const auto before = Programs.Created;
            GLuint output = 0;
            Check(loader.ProcessTextureGPUScaleToTexture(16, 16, 2, pixels.data(), output) && output,
                  "direct RGBA scaling succeeds after a settings change");
            Check(Programs.Created == before + added, "load only required RGB and alpha programs");
        };
        direct(RGB::Spline36, TA::Bilinear, 1);
        direct(RGB::Spline36, TA::Spline36, 0);
        direct(RGB::XBRZ, TA::Bilinear, 2);
        direct(RGB::Spline36, TA::XBRZ, 1);
        direct(RGB::Spline36, TA::Bilinear, 0);

        const auto cache = [&](bool filtered, bool mips, size_t added) {
            loader.SetFilterableSampling(filtered);
            loader.SetFilterableMipAlphaHandling(mips);
            const auto before = Programs.Created;
            GLuint target = loader.GenerateTexture(32, 32, 1, 2);
            Check(loader.ProcessTextureGPUScaleToCacheLayer(16, 16, 2, pixels.data(), outputFmt_RGB6A5,
                      RGB6RepackPolicy::NativeRGB5Expansion, false, target, 0, nullptr, mips),
                  "switch from direct presentation to the texture cache");
            loader.DeleteTexture(target);
            Check(Programs.Created == before + added, "load only the selected repack and mip programs");
        };
        cache(false, false, 1);
        cache(true, false, 1);
        cache(true, true, 1);
        cache(false, false, 0);
        if (GLAD_GL_VERSION_4_3)
        {
            direct(RGB::NNEDI3, TA::NNEDI3, 2);
            direct(RGB::ArtCNN, TA::Bilinear, 11); // Two colour conversions, midpoint alpha, eight model passes.
            direct(RGB::ArtCNNDN, TA::Bilinear, 8);
            direct(RGB::ArtCNN, TA::Bilinear, 0);
            direct(RGB::CuNNy4x32, TA::Bilinear, RendererSettings::GLCuNNyMaxConvPasses + 2);
        }
        direct(RGB::Spline36, TA::Bilinear, 0);
        Check(glGetError() == GL_NO_ERROR, "scaler program transitions preserve GL state");
    }

    static void TextureScaleWorkspaces(bool compute)
    {
        TexcacheOpenGLLoader loader(compute), other(compute);
        using Algorithm = RendererSettings::GLScaleAlgorithm;
        loader.SetScalingAlgorithm(Algorithm::Spline36);
        other.SetScalingAlgorithm(Algorithm::Spline36);
        const auto scale = [](TexcacheOpenGLLoader& target, u32 size, u32 color) {
            std::vector<u32> input(size * size, color), output;
            Check(target.ProcessTextureGPUScale(size, size, 2, input.data(), output),
                  "scale scratch contents");
            Check(output.size() == size * size * 4 &&
                  std::all_of(output.begin(), output.end(), [color](u32 c) { return c == color; }),
                  "workspace did not replace the previous source");
        };
        loader.AdvanceWorkspaceFrame();
        const auto& stats = loader.GetWorkspaceStats();
        scale(loader, 16, 0xff0000ff);
        Check(stats.Created == 2 && stats.ActiveBytes == 16 * 16 * 20,
              "Spline36 with bilinear alpha allocates only source and destination");
        scale(other, 16, 0xff00ff00);
        scale(loader, 32, 0xffffffff);
        scale(loader, 16, 0xffff0000);
        Check(stats.Created == 4 && stats.Reused == 1 && stats.IdleBytes == 32 * 32 * 20,
              "returning to an earlier size reuses its scratch");
        // Simulate a refused allocation without actually exhausting driver memory.
        static auto generate = glad_glGenTextures;
        generate = glad_glGenTextures;
        glad_glGenTextures = [](GLsizei, GLuint* name) {
            glad_glGenTextures = generate;
            *name = 0;
        };
        scale(loader, 64, 0xff00ff00);
        Check(stats.Failed == 1 && stats.IdleBytes == 0 && stats.ActiveBytes == 64 * 64 * 20,
              "failed allocation drops idle scratch and retries the current source");
        scale(loader, 512, 0xffffffff);
        scale(loader, 16, 0xffff0000);
        Check(stats.IdleBytes <= 4 * 1024 * 1024 && stats.Released > 0,
              "oversized active workspace bypasses idle retention");
        for (int i = 0; i < 120; ++i) loader.AdvanceWorkspaceFrame();
        Check(!stats.ActiveBytes && !stats.IdleBytes && other.GetWorkspaceStats().ActiveBytes,
              "idle release is local to one texture cache");
        scale(loader, 16, 0xff00ff00);
        loader.ReleaseWorkspaces();
        Check(!stats.ActiveBytes && !stats.IdleBytes && glGetError() == GL_NO_ERROR,
              "workspace can be rebuilt after idle release and reset");
    }

    static void DeferredAffineWindowChanges(GLRenderer& renderer, bool engineB)
    {
        renderer.Reset();
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        auto& regs = engine.GPU2D;
        renderer.NeedPartialRender = false;
        engine.GPU.ScreensEnabled = regs.Enabled = true;
        regs.ForcedBlank = 0;
        regs.LayerEnable = 1;
        int nextLine = 0;
        const auto update = [&](int line, u32 windows) {
            if (line == 0)
            {
                engine.LastLine = 0;
                nextLine = 0;
            }
            for (; nextLine <= line; ++nextLine)
            {
                if (nextLine == line)
                    regs.DispCnt = (1u << 16) | (1u << 8) | windows;
                engine.GPU.VCount = nextLine;
                engine.UpdateAndRender(nextLine);
            }
            Check(glGetError() == GL_NO_ERROR, "deferred affine window updates");
        };
        auto& trace = engine.WholeSceneCurrentUpdateDebugTrace;
        update(0, 0x6000);
        trace = {};
        update(0, 0);
        Check(trace.StateDirtyDispCntDiff == 0x6000 && trace.StateDirtyReasonMask != 0,
              "initial window disable still invalidates the compositor");
        Check(engine.HasSupportedDeferredStrictAffineRecordedState(),
              "windows disabled before the first visible row permit immediate affine enhancement");
        update(124, 0x6000);
        update(125, 0);
        Check(!engine.HasSupportedDeferredStrictAffineRecordedState(),
              "a mid-frame window pulse invalidates even an initially window-free frame");

        trace = {};
        update(0, 0x2000);
        Check(!engine.HasSupportedDeferredStrictAffineRecordedState(),
              "turning on a window at line zero is still unsupported");
        trace = {};
        update(124, 0);
        Check(!engine.HasSupportedDeferredStrictAffineRecordedState(),
              "turning off a window after visible rows cannot enable whole-frame enhancement");
        renderer.Reset();
    }

    static void ExtendedBGPaletteSlots(GLRenderer& renderer, bool engineB)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        auto& gpu = engine.GPU;
        auto& regs = engine.GPU2D;
        gpu.ScreensEnabled = true;
        gpu.PaletteDirty = 0;
        regs.Enabled = true;
        regs.ForcedBlank = 0;
        regs.DispCnt = (1u << 30) | (1u << 16) | 0xF00;
        regs.LayerEnable = 0xF;
        // Four 256-colour text BGs, each using its corresponding palette slot.
        for (auto& cnt : regs.BGCnt) cnt = 1u << 7;
        auto* mapping = engineB ? gpu.VRAMMap_BBGExtPal : gpu.VRAMMap_ABGExtPal;
        const u32 bank = engineB ? 7 : 4;
        for (int slot = 0; slot < 4; ++slot) mapping[slot] = 1u << bank;
        engine.UpdateAndRender(0);
        engine.UpdateAndRender(0);
        for (u32 bit = 0; bit < 64; ++bit)
        {
            engine.WholeSceneCurrentUpdateDebugTrace = {};
            gpu.VRAMDirty[bank][bit] = true;
            engine.UpdateAndRender(0);
            Check(engine.WholeSceneCurrentUpdateDebugTrace.PaletteLayerDirtyMask == (1u << (bit / 16)),
                  "extended palette update invalidates only its own BG slot");
            engine.WholeSceneCurrentUpdateDebugTrace = {};
            engine.UpdateAndRender(0);
            Check(engine.WholeSceneCurrentUpdateDebugTrace.PaletteLayerDirtyMask == 0,
                  "clean extended palettes do not invalidate BG layers");
        }
    }
    static void CNNPrecision(GLRenderer& renderer, bool requested, bool vectors)
    {
        // Advertise FP16 even on FP32-only test hosts and reject the optional
        // sources. Both model families must retry cleanly and stay reusable.
        static int halfSources;
        static int expandedPasses;
        static const auto originalSource = glad_glShaderSource;
        halfSources = 0;
        expandedPasses = 0;
        QScopedValueRollback<PFNGLPROGRAMBINARYPROC> noBinary(glad_glProgramBinary, nullptr);
        QScopedValueRollback<PFNGLGETSTRINGIPROC> extensions(glad_glGetStringi, [](GLenum, GLuint) {
            return reinterpret_cast<const GLubyte*>("GL_EXT_shader_explicit_arithmetic_types_float16");
        });
        QScopedValueRollback<PFNGLSHADERSOURCEPROC> sources(glad_glShaderSource,
            [](GLuint shader, GLsizei count, const GLchar* const* text, const GLint* lengths) {
                if (count == 1 && std::strstr(text[0], ") * s0_0_0.x + V4(") &&
                    !std::strstr(text[0], "M4("))
                    ++expandedPasses;
                if (count == 1 && std::strstr(text[0], "#define MELONDS_CNN_FP16 1"))
                {
                    ++halfSources;
                    const char* invalid = "#version 430 core\n#error rejected half precision";
                    originalSource(shader, 1, &invalid, nullptr);
                }
                else
                    originalSource(shader, count, text, lengths);
            });
        auto& programs = renderer.ReconstructionPrograms;
        Check(programs.EnsureArtCNNComputePrograms() && programs.EnsureCuNNyPrograms(),
              "FP32 convolution programs are available after optional FP16 rejection");
        Check(halfSources == (requested ? 20 : 0), "FP16 is opt-in for all 14 ArtCNN and six CuNNy passes");
        Check(expandedPasses == (requested && vectors ? 4 : 0), "only FP16 CuNNy Conv1..4 expand matrix products");
        const int compiled = CompileCalls;
        Check(programs.EnsureArtCNNComputePrograms() && programs.EnsureCuNNyPrograms() && CompileCalls == compiled,
              "the FP32 fallback is reused");
    }

    static void FailedLazyProgram(GLRenderer& renderer, int scaler, bool engineB)
    {
        auto& engine = static_cast<GLRenderer2D&>(*(engineB ? renderer.Rend2D_B : renderer.Rend2D_A));
        FailCompileAt = CompileCalls + 2;
        bool ok = scaler == 0 ? engine.Parent.ReconstructionPrograms.EnsureArtCNNComputePrograms()
                : scaler == 1 ? engine.Parent.ReconstructionPrograms.EnsureNNEDI3ComputePrograms()
                              : engine.Parent.ReconstructionPrograms.EnsureCuNNyPrograms();
        FailCompileAt = 0;
        Check(!ok, "injected lazy scaler compilation failure");
    }
    static void BothScalers(GLRenderer& renderer, bool aFirst)
    {
        auto& a = static_cast<GLRenderer2D&>(*renderer.Rend2D_A);
        auto& b = static_cast<GLRenderer2D&>(*renderer.Rend2D_B);
        Scalers(aFirst ? a : b);
        const int compiled = CompileCalls;
        Scalers(aFirst ? b : a);
        Check(CompileCalls == compiled, "the second 2D engine reuses the same scaler programs");
        Check(renderer.ReconstructionPrograms.Spline36Row() && renderer.ReconstructionPrograms.Spline36Column(),
              "both Spline36 passes are available");
        Check(a.Spline36RowTexture && b.Spline36RowTexture && a.Spline36RowTexture != b.Spline36RowTexture,
              "each 2D engine owns its Spline36 row texture");
    }
    static void Scalers(GLRenderer2D& engine)
    {
        Check(engine.Parent.ReconstructionPrograms.EnsureArtCNNComputePrograms(), "lazy ArtCNN compilation");
        Check(engine.Parent.ReconstructionPrograms.EnsureNNEDI3ComputePrograms(), "lazy NNEDI3 compilation");
        Check(engine.Parent.ReconstructionPrograms.EnsureCuNNyPrograms(), "lazy CuNNy compilation");
        engine.Scratch.EnsureAlphaTextures(8, 8, 2);
        GLuint textures[2]{};
        glGenTextures(2, textures);
        for (GLuint texture : textures)
        {
            glBindTexture(GL_TEXTURE_2D, texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 512, 384, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        }
        for (int algorithm = 0; algorithm < 6; ++algorithm)
        {
            engine.SetWholeSceneScaleAlgorithm(RendererSettings::GetScaleAlgorithm(algorithm));
            engine.RenderNativeFinalUpscaleToTexture(textures[0], textures[1]);
        }
        glDeleteTextures(2, textures);
    }
};
}

static void TestColdTextureArrays(bool compute)
{
    using namespace melonDS;
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.MapVRAM_AB(0, 0x83);
    gpu.VRAMDirty[0][0] = true;
    TexcacheOpenGL cache(gpu, TexcacheOpenGLLoader(compute), 1);
    u8 dirty;
    auto read = [&](u32 param, bool expectedHit) {
        GLuint handle = 0;
        u32 layer, *helper;
        bool hit = false;
        cache.GetTexture((7u << 26) | param, 0, handle, layer, helper, nullptr, nullptr, &hit);
        Check(hit == expectedHit && glIsTexture(handle), "array lookup after memory pressure");
        return handle;
    };
    cache.Update(dirty);
    cache.BeginRenderFrame();
    const auto cold = read(0, false);
    const auto hot = read(1u << 20, false);
    Check(hot == read((1u << 20) | 32u, false), "shared array test setup");
    for (int i = 0; i < 240; ++i) cache.Update(dirty);
    Check(glIsTexture(cold) && glIsTexture(hot), "skipped frames preserve all referenced arrays");
    cache.BeginRenderFrame();
    read(1u << 20, true);
    for (int i = 0; i < 120; ++i) cache.Update(dirty);
    Check(!glIsTexture(cold) && glIsTexture(hot), "only the wholly cold array can be released");
    cache.BeginRenderFrame();
    read((1u << 20) | 32u, true);
    read(0, false);
    cache.Reset();
}

static void TestDeferredDirectColorTexture()
{
    using namespace melonDS;
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    gpu.MapVRAM_AB(0, 0x83);
    for (u32 i = 0; i < 64; ++i)
    {
        const u16 pixel = 0x8000 | ((i * 719) & 0x7FFF);
        std::memcpy(gpu.VRAM_A + i * 2, &pixel, sizeof(pixel));
    }
    gpu.VRAMDirty[0][0] = true;

    TexcacheOpenGLLoader reader(true);
    Texcache<TexcacheOpenGLLoader, GLuint> cache(gpu, reader);
    RendererSettings::TextureScalingSettings settings;
    settings.Enabled = true;
    settings.Deferred = true;
    cache.ApplyTextureSettings(2, {}, settings);

    std::vector<u32> first, rewritten, enhanced;
    for (u32 frame = 0; frame <= 19; ++frame)
    {
        if (frame == 9)
        {
            const u16 pixel = 0x001F;
            std::memcpy(gpu.VRAM_A, &pixel, sizeof(pixel));
            gpu.VRAMDirty[0][0] = true;
        }
        if (frame == 19)
        {
            settings.Deferred = false;
            cache.ApplyTextureSettings(2, {}, settings);
        }
        u8 dirty;
        cache.Update(dirty);
        cache.BeginRenderFrame();
        GLuint texture;
        u32 layer, factor, *helper;
        cache.GetTexture(7u << 26, frame, texture, layer, helper, nullptr, nullptr, nullptr, &factor);
        Check(factor == (frame < 18 ? 1u : 2u), "direct-color rewrite must restart deferred promotion");
        std::vector<u32> pixels;
        Check(reader.ReadTextureLayerPreviewRGBA8(texture, layer, 8 * factor, 8 * factor,
                  outputFmt_RGB6A5, pixels), "read direct-color cache layer");
        if (frame == 0) first = pixels;
        if (frame == 9) rewritten = pixels;
        if (frame == 18) enhanced = pixels;
        if (frame < 9) Check(pixels == first, "palette selection changed a pending direct-color texture");
        else if (frame < 18) Check(pixels == rewritten && pixels != first, "stale direct-color fallback");
        else if (frame == 19) Check(pixels == enhanced, "direct-color promotion differs from eager scaling");
    }
    cache.Reset();
}

// Use the textured clear image so a worker that sees empty texture mirrors
// produces a different guest capture even when the saved polygon list is empty.
static void TestSoftwareCheckpoint(bool threaded)
{
    using namespace melonDS;
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    auto& renderer = gpu.GetRenderer();
    RendererSettings settings{};
    settings.Threaded = threaded;
    renderer.SetRenderSettings(settings);
    if (threaded) renderer.Finish3DRendering();

    gpu.VCount = 0;
    gpu.ScreensEnabled = true;
    gpu.GPU3D.SetEnabled(true, true);
    gpu.GPU3D.RenderDispCnt = 1u << 14;
    gpu.MapVRAM_CD(3, 0x80);
    gpu.CaptureCnt = (1u << 31) | (1u << 24) | (3u << 20) | (3u << 16);
    gpu.CaptureEnable = true;

    const auto renderColor = [&](u16 color)
    {
        gpu.MapVRAM_AB(0, 0x80);
        gpu.WriteVRAM_LCDC<u16>(0x06800000, color);
        gpu.MapVRAM_AB(0, 0x93); // texture slot 2, the clear-color bitmap
        renderer.Start3DRendering();
        renderer.Finish3DRendering();
    };
    const auto captured = [&]()
    {
        renderer.DrawScanline(0);
        return gpu.ReadVRAM_LCDC<u16>(0x06860000);
    };

    renderColor(0x801F);
    Check(captured() == 0x801F, "software fixture captures red");
    Savestate saved;
    gpu.DoSavestate(&saved);
    saved.Finish();
    renderer.Finish3DRendering();
    Check(!saved.Error && captured() == 0x801F, "saving preserves software capture input");

    renderColor(0x83E0);
    Check(captured() == 0x83E0, "software fixture captures green on abandoned timeline");
    Savestate loaded(saved.Buffer(), saved.Length(), false);
    gpu.DoSavestate(&loaded);
    renderer.Finish3DRendering();
    Check(!loaded.Error && captured() == 0x801F, "first software capture uses restored textures");
}

// At the end of HBlank 262 the next frame's first OBJ row is already
// latched. Load must reconstruct it even if the old timeline hid the sprite.
static void TestFirstSpriteRow(bool useGL, bool compute)
{
    using namespace melonDS;
    auto nds = std::make_unique<NDS>();
    nds->Reset();
    auto& gpu = nds->GPU;
    if (useGL) gpu.SetRenderer(std::make_unique<GLRenderer>(*nds, compute));
    auto& renderer = gpu.GetRenderer();
    RendererSettings settings{};
    settings.ScaleFactor = 1;
    settings.Threaded = false;
    renderer.SetRenderSettings(settings);
    int current = 0, count = 0;
    while (renderer.NeedsShaderCompile()) renderer.ShaderCompileStep(current, count);

    auto& sub = gpu.GPU2D_B;
    gpu.ScreensEnabled = gpu.ScreenSwap = sub.Enabled = true;
    sub.DispCnt = (1u << 16) | (1u << 12);
    sub.LayerEnable = 16;
    sub.OBJEnable = true;
    gpu.MapVRAM_CD(3, 0x84);
    gpu.WriteVRAM_BOBJ<u16>(0, 0x1111);
    gpu.WritePalette<u16>(0x602, 0x7fff);
    auto* oam = reinterpret_cast<u16*>(gpu.OAM + 0x400);
    for (int i = 1; i < 128; ++i) oam[4*i] = 0x0200;
    oam[0] = oam[1] = oam[2] = 0;
    gpu.VCount = 262;
    renderer.DrawSprites(0);
    Savestate saved;
    gpu.DoSavestate(&saved);
    saved.Finish();
    oam[0] = 0x0200;
    gpu.OAMDirty |= 2;
    renderer.DrawSprites(0);
    Savestate loaded(saved.Buffer(), saved.Length(), false);
    gpu.DoSavestate(&loaded);
    Check(!saved.Error && !loaded.Error, "round-trip frame-end OBJ state");
    gpu.StartScanline(0);
    nds->CancelEvent(Event_LCD);
    for (u32 y = 0; y < 192; ++y)
    {
        gpu.VCount = y;
        renderer.DrawScanline(y);
        if (y < 191) renderer.DrawSprites(y + 1);
    }
    gpu.StartScanline(192);
    nds->CancelEvent(Event_LCD);
    renderer.SwapBuffers();
    void *top = nullptr, *bottom = nullptr;
    std::vector<u32> image;
    if (!renderer.GetFramebuffers(&top, &bottom))
    {
        image.resize(2 * 256 * 192);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glBindTexture(GL_TEXTURE_2D_ARRAY, *static_cast<GLuint*>(top));
        glGetTexImage(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA, GL_UNSIGNED_BYTE, image.data());
        bottom = image.data() + 256 * 192;
    }
    const auto* row = static_cast<const u32*>(bottom);
    Check((row[0] & 0xffffff) == 0xfbfbfb && (row[4] & 0xffffff) == 0,
          "first restored scanline contains the saved white sprite over black");
}

int RunGLRendererLifetimeTests(bool checkpointOnly)
{
    using namespace melonDS;
    try
    {
        QSurfaceFormat format;
        format.setVersion(4, 3); format.setProfile(QSurfaceFormat::CoreProfile);
        QOpenGLContext context; context.setFormat(format);
        Check(context.create(), "create GL context");
        QOffscreenSurface surface; surface.setFormat(context.format()); surface.create();
        Check(context.makeCurrent(&surface), "make GL context current");
        Check(gladLoadGLLoader([](const char* name) -> void* {
            return reinterpret_cast<void*>(QOpenGLContext::currentContext()->getProcAddress(name));
        }), "load OpenGL entry points");
        WideMelon::Configure(256, 2, 192, false, false);
        if (checkpointOnly)
        {
            TestSoftwareCheckpoint(false);
            TestSoftwareCheckpoint(true);
            TestFirstSpriteRow(false, false);
            TestFirstSpriteRow(true, false);
            TestFirstSpriteRow(true, true);
            GLRendererLifetimeTestAccess::CheckComputeProjection();
            for (bool compute : {false, true})
            for (auto view : {WideMelon::Configuration{256, 192}, WideMelon::Configuration{342, 192},
                              WideMelon::Configuration{320, 224}})
            {
                view.Target = WideMelon::Both;
                WideMelon::ApplyConfiguration(view);
                for (int scale : {1, 2})
                    GLRendererLifetimeTestAccess::CheckSSAO(compute, scale);
                if (!WideMelon::Enabled())
                    GLRendererLifetimeTestAccess::CheckSSAO(compute, 2, true);
            }
            for (bool compute : {false, true})
            for (int width : {256, 342})
            {
                WideMelon::ApplyConfiguration({width, 192, WideMelon::Both});
                auto nds = std::make_unique<NDS>();
                nds->Reset();
                nds->GPU.SetRenderer(std::make_unique<GLRenderer>(*nds, compute));
                auto* renderer = dynamic_cast<GLRenderer*>(&nds->GPU.GetRenderer());
                Check(renderer != nullptr, "initialize checkpoint renderer");
                RendererSettings settings{};
                settings.ScaleFactor = 2;
                renderer->SetRenderSettings(settings);
                GLRendererLifetimeTestAccess::CheckpointFeedback(*renderer);
            }
            std::puts("[checkpoint] Software, Classic and Compute raster and VRAM feedback passed");
            return 0;
        }
        InstallHooks();
        TestUniformLocations();
        TestShaderHelpers();
        TestProgramBinaries();
        TestDeferredDirectColorTexture();
        TestColdTextureArrays(false);
        TestColdTextureArrays(true);
        {
            // 0x8080 looks like an unsynced capture if the GPU flags are not
            // initialized. Construction must not sync through a null renderer.
            void* storage = ::operator new(sizeof(NDS));
            std::memset(storage, 0x80, sizeof(NDS));
            NDS* console = new (storage) NDS();
            console->~NDS();
            ::operator delete(storage);
        }
        CheckReleased("GPU construction with nonzero capture-flag storage");
        GLRendererLifetimeTestAccess::AffineInputs standardInputs[2];
        auto nds = std::make_unique<NDS>();
        nds->GPU.Reset();
        for (bool compute : {false, true})
        {
            {
                auto scene = std::make_unique<NDS>();
                scene->Reset();
                auto renderer = std::make_unique<GLRenderer>(*scene, compute);
                const int queries = TextureLimitQueries;
                FailTextureLimit = true;
                const bool valid = GLRendererLifetimeTestAccess::ReadTextureLimit(*renderer) > 0;
                FailTextureLimit = false;
                Check(!valid && TextureLimitQueries == queries + 1, "fresh renderer queries its own GL limit");
                scene->GPU.SetRenderer(std::move(renderer));
                Check(TestScenes::CheckLiveAffineLayers(scene->GPU, true), "live 3D affine companion stability");
                auto& active = static_cast<GLRenderer&>(scene->GPU.GetRenderer());
                Check(GLRendererLifetimeTestAccess::ReadTextureLimit(active) > 0 &&
                      TextureLimitQueries == queries + 2, "invalid texture size retries once and caches success");
                GLRendererLifetimeTestAccess::CachedSpriteStorage(active);
            }
            CheckReleased("live affine layers");
            {
                auto scene = std::make_unique<NDS>();
                scene->Reset();
                scene->GPU.SetRenderer(std::make_unique<GLRenderer>(*scene, compute));
                GLRendererLifetimeTestAccess::WindowBatching(scene->GPU);
            }
            CheckReleased("rectangular window batching");
            {
                auto scene = std::make_unique<NDS>();
                scene->Reset();
                scene->GPU.SetRenderer(std::make_unique<GLRenderer>(*scene, compute));
                GLRendererLifetimeTestAccess::ZeroStrengthBrightness(scene->GPU);
            }
            CheckReleased("zero-strength brightness");
            PoisonedConstruction<GLRenderer>(*nds, compute);
            {
                GLRenderer parent(*nds, compute);
                PoisonedConstruction<GLRenderer2D>(nds->GPU.GPU2D_A, parent);
                PoisonedConstruction<GLRenderer2D>(nds->GPU.GPU2D_B, parent);
                PoisonedConstruction<GLRenderer3D>(nds->GPU.GPU3D, parent);
                PoisonedConstruction<ComputeRenderer3D>(nds->GPU.GPU3D, parent);
            }
            CheckReleased("nonzero-memory construction without Init");
            for (bool half : {false, true})
            {
                for (bool vectors : {false, true})
                {
                    GLRenderer renderer(*nds, compute, true, half, vectors);
                    GLRendererLifetimeTestAccess::CNNPrecision(renderer, half, vectors);
                }
            }
            CheckReleased("optional FP16 fallback");

            // Record all initialization compile calls, then inject failures in
            // parent shaders, early/late shared 2D shaders and classic 3D shaders.
            CompileCalls = 0;
            int initCompiles = 0;
            {
                GLRenderer renderer(*nds, compute);
                Check(renderer.Init(), "normal renderer initialization");
                initCompiles = CompileCalls;
                RendererSettings settings{};
                settings.ScaleFactor = 2;
                // The direct presentation probes below exercise enhanced-only inputs.
                GLRendererLifetimeTestAccess::CompositorSwitching(renderer, settings);
                GLRendererLifetimeTestAccess::InactiveCaptureEligibility(renderer);
                GLRendererLifetimeTestAccess::StrictAffineRowEpochReuse(renderer);
                GLRendererLifetimeTestAccess::DeferredPromotionRollback(renderer);
                GLRendererLifetimeTestAccess::CaptureProbeIsolation(renderer);
                GLRendererLifetimeTestAccess::PostprocessingNativeArtwork(renderer, false);
                GLRendererLifetimeTestAccess::PostprocessingNativeArtwork(renderer, true);
                GLRendererLifetimeTestAccess::BitmapCoveragePriority(renderer);
                GLRendererLifetimeTestAccess::CaptureSpriteInvalidation(renderer);
                GLRendererLifetimeTestAccess::RestoredCaptureBank(renderer);
                GLRendererLifetimeTestAccess::CaptureColorPrecision(renderer);
                GLRendererLifetimeTestAccess::HybridLCDColourPrecision(renderer);
                GLRendererLifetimeTestAccess::HybridFallback3DCoverage(renderer);
                GLRendererLifetimeTestAccess::Direct3DOverBitmap(renderer);
                GLRendererLifetimeTestAccess::CaptureReadbackReuse(renderer);
                GLRendererLifetimeTestAccess::CaptureBackedPartialFrame(renderer);
                GLRendererLifetimeTestAccess::CopiedCaptureStorage(renderer);
                GLRendererLifetimeTestAccess::BitmapRowReference(renderer, false);
                GLRendererLifetimeTestAccess::BitmapRowReference(renderer, true);
                GLRendererLifetimeTestAccess::AffineScanlineStepReference(renderer, standardInputs[compute]);
                if (compute)
                {
                    GLRendererLifetimeTestAccess::FirstScanlineEligibility(renderer);
                    GLRendererLifetimeTestAccess::FragmentationReference(renderer);
                }
                if (!compute) GLRendererLifetimeTestAccess::UniformUploads(renderer);
                GLRendererLifetimeTestAccess::ResultAlphaScratchStorage(renderer, false);
                GLRendererLifetimeTestAccess::ResultAlphaScratchStorage(renderer, true);
                GLRendererLifetimeTestAccess::ReconstructionScratchStorage(renderer, false);
                GLRendererLifetimeTestAccess::ReconstructionScratchStorage(renderer, true);
                GLRendererLifetimeTestAccess::TightBGUploads(renderer, false);
                GLRendererLifetimeTestAccess::TightBGUploads(renderer, true);
                GLRendererLifetimeTestAccess::ExtendedBitmapVRAMRanges(renderer, false);
                GLRendererLifetimeTestAccess::ExtendedBitmapVRAMRanges(renderer, true);
                GLRendererLifetimeTestAccess::ExtendedBGPaletteSlots(renderer, false);
                GLRendererLifetimeTestAccess::ExtendedBGPaletteSlots(renderer, true);
                for (auto algorithm : {RendererSettings::GLScaleAlgorithm::CuNNy4x32,
                    RendererSettings::GLScaleAlgorithm::ArtCNN, RendererSettings::GLScaleAlgorithm::NNEDI3,
                    RendererSettings::GLScaleAlgorithm::XBRZ})
                {
                    GLRendererLifetimeTestAccess::OrdinarySpriteSurface(renderer, false, algorithm);
                    GLRendererLifetimeTestAccess::OrdinarySpriteSurface(renderer, true, algorithm);
                    GLRendererLifetimeTestAccess::HistoricalBGPreparation(renderer, false, algorithm);
                    GLRendererLifetimeTestAccess::HistoricalBGPreparation(renderer, true, algorithm);
                    GLRendererLifetimeTestAccess::SpriteArtworkCache(renderer, false, algorithm);
                    GLRendererLifetimeTestAccess::SpriteArtworkCache(renderer, true, algorithm);
                    GLRendererLifetimeTestAccess::BackgroundArtworkCache(renderer, false, algorithm);
                    GLRendererLifetimeTestAccess::BackgroundArtworkCache(renderer, true, algorithm);
                }
                for (int scale : {2, 4})
                    for (auto filter : {RendererSettings::GLScaleAlgorithm::Spline36, RendererSettings::GLScaleAlgorithm::ArtCNN,
                                        RendererSettings::GLScaleAlgorithm::ArtCNNDN, RendererSettings::GLScaleAlgorithm::NNEDI3,
                                        RendererSettings::GLScaleAlgorithm::XBRZ})
                    {
                        GLRendererLifetimeTestAccess::HistoricalTextStrips(renderer, false, filter, scale);
                        GLRendererLifetimeTestAccess::HistoricalTextStrips(renderer, true, filter, scale);
                    }
                GLRendererLifetimeTestAccess::FilterHistoryChanges(renderer);
                GLRendererLifetimeTestAccess::CaptureBitmapLiveSprites(renderer);
                GLRendererLifetimeTestAccess::TextureScalePrograms(compute);
                GLRendererLifetimeTestAccess::TextureScaleWorkspaces(compute);
                GLRendererLifetimeTestAccess::DeferredAffineWindowChanges(renderer, false);
                GLRendererLifetimeTestAccess::DeferredAffineWindowChanges(renderer, true);
                for (int i = 0; i <= int(RendererSettings::GLScaleAlgorithm::CuNNy4x32); ++i)
                {
                    const auto algorithm = RendererSettings::GLScaleAlgorithm(i);
                    GLRendererLifetimeTestAccess::DeferredTextWrites(renderer, false, algorithm);
                    GLRendererLifetimeTestAccess::DeferredTextWrites(renderer, true, algorithm);
                }
            }
            CheckReleased("normal initialization");
            {
                GLRenderer renderer(*nds, compute, false);
                Check(renderer.Init(), "initialize with only the ordinary compositor");
                GLRendererLifetimeTestAccess::RetryEnhancedCompositor(renderer);
            }
            CheckReleased("retry enhanced compositor after failed switch");
            nds->GPU.Reset();
            for (int failure : {1, 2, 8, 17, initCompiles - 1, initCompiles})
            {
                CompileCalls = 0; FailCompileAt = failure;
                nds->GPU.SetRenderer(std::make_unique<GLRenderer>(*nds, compute));
                Check(dynamic_cast<SoftRenderer*>(&nds->GPU.GetRenderer()), "failed initialization selects Software");
                FailCompileAt = 0;
                CheckReleased("failed initialization and software fallback");
            }
        }

        for (int scaler = 0; scaler < 3; ++scaler)
        {
            for (bool engineB : {false, true})
            {
                {
                    GLRenderer renderer(*nds, true);
                    Check(renderer.Init(), "initialize before lazy failure");
                    GLRendererLifetimeTestAccess::FailedLazyProgram(renderer, scaler, engineB);
                }
                CheckReleased("partial lazy scaler failure, either engine");
            }
        }

        // Recreate both backends in one surviving context, including scale
        // changes and interrupted asynchronous Compute shader compilation.
        for (int cycle = 0; cycle < 4; ++cycle)
        {
            for (bool compute : {false, true})
            {
                nds->GPU.SetRenderer(std::make_unique<GLRenderer>(*nds, compute));
                auto* renderer = dynamic_cast<GLRenderer*>(&nds->GPU.GetRenderer());
                Check(renderer != nullptr, "renderer switch succeeds");
                RendererSettings settings{};
                settings.ScaleFactor = 2;
                settings.HiresCoordinates = true;
                settings.WholeScene2D.Enabled = true;
                settings.WholeScene2D.Mode = RendererSettings::WholeScene2DScaleMode::ConservativeHybridUpscale;
                settings.WholeScene2D.Algorithm = RendererSettings::GLScaleAlgorithm::Spline36;
                settings.CutsceneScaler = (cycle % 2 == 0) ? 7 : 0;
                renderer->SetRenderSettings(settings);
                int current = 0, count = 0;
                // A failed link must discard the entire pending batch and
                // retry all Compute shaders through the serial path once.
                const bool retry = compute && cycle == 1 && melonDS::OpenGL::ParallelCompilerFunction();
                const int before = CompileCalls;
                if (retry) FailCompileAt = before + 2;
                for (int i = 0; renderer->NeedsShaderCompile() && i < (cycle == 0 ? 3 : 100); ++i)
                    renderer->ShaderCompileStep(current, count);
                FailCompileAt = 0;
                if (retry) Check(count > 0 && CompileCalls - before >= 2 * count, "failed Compute batch retried");
                if (cycle != 0) Check(!renderer->NeedsShaderCompile(), "Compute compilation completes");
                GLRendererLifetimeTestAccess::BothScalers(*renderer, cycle % 2 != 0);
                settings.ScaleFactor = 1;
                renderer->SetRenderSettings(settings);
                settings.ScaleFactor = 2;
                renderer->SetRenderSettings(settings);
                if (compute) renderer->ShaderCompileStep(current, count);
                nds->GPU.SetRenderer(nullptr);
                CheckReleased("renderer/scaler/scale switches");
            }
        }
        nds.reset();
        // A game restart may change widescreen dimensions and capture overlap
        // without replacing the GL context. Teardown must precede the change.
        const auto originalWide = WideMelon::CurrentConfiguration();
        for (bool compute : {false, true})
        for (const auto config : {
            WideMelon::Configuration{342, 192, 0, true, false},
            WideMelon::Configuration{682, 192, 2, true, true},
            WideMelon::Configuration{256, 342, 1, true, true},
            WideMelon::Configuration{256, 342, 2, false, false},
            WideMelon::Configuration{384, 288, 2, true, true},
            WideMelon::Configuration{512, 288, 0, false, false},
            WideMelon::Configuration{384, 512, 1, true, false},
            WideMelon::Configuration{256, 192, 0, true, false}})
        {
            WideMelon::ApplyConfiguration(config);
            nds = std::make_unique<NDS>();
            nds->Reset();
            nds->SetRenderer(std::make_unique<GLRenderer>(*nds, compute));
            auto* renderer = dynamic_cast<GLRenderer*>(&nds->GetRenderer());
            Check(renderer != nullptr, "widescreen restart renderer initialization");
            RendererSettings settings{};
            settings.ScaleFactor = 2;
            renderer->SetRenderSettings(settings);
            int current = 0, count = 0;
            while (renderer->NeedsShaderCompile()) renderer->ShaderCompileStep(current, count);
            void* top = nullptr;
            void* bottom = nullptr;
            Check(!renderer->GetFramebuffers(&top, &bottom) && top, "widescreen restart GL framebuffer");
            glBindTexture(GL_TEXTURE_2D_ARRAY, *static_cast<GLuint*>(top));
            GLint width = 0, height = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_WIDTH, &width);
            glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY, 0, GL_TEXTURE_HEIGHT, &height);
            Check(width == config.Width * 2 && height == config.Height * 2,
                  "widescreen restart allocates the requested output dimensions");
            if (config.Width==384 && config.Height==288)
                GLRendererLifetimeTestAccess::RectangularBorders(*renderer);
            if (WideMelon::Enabled())
                GLRendererLifetimeTestAccess::CopiedWideCaptureStorage(*renderer);
            if (config.Width == 342)
            {
                settings.WholeScene2D.Enabled = true;
                renderer->SetRenderSettings(settings);
                GLRendererLifetimeTestAccess::Direct3DOverBitmap(*renderer);
                GLRendererLifetimeTestAccess::AffineScanlineStepReference(*renderer, standardInputs[compute]);
            }
            nds.reset();
            CheckReleased("widescreen restart");
        }
        WideMelon::ApplyConfiguration(originalWide);
        CheckReleased("shutdown");
        std::printf("[GL lifetime] PASS: %zu programs, %zu shaders, %zu textures, %zu buffers, %zu framebuffers, %zu vertex arrays, %zu samplers\n",
                    Programs.Created, Shaders.Created, Textures.Created, Buffers.Created,
                    Framebuffers.Created, VertexArrays.Created, Samplers.Created);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "[GL lifetime] FAIL: %s\n", error.what());
        return 1;
    }
}
