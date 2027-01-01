// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "MovieDetector.h"
#include "GPU3D_TexcacheOpenGL.h"
#include <cstdio>
#include <cstdlib>

namespace melonDS
{
// Each route owns its scaler scratch. Its output survives draws on the other route.
class GLMoviePresentation
{
  public:
    MovieDetector Detector;
    explicit GLMoviePresentation(bool compute) : Direct(compute), Sub(compute), Texture(compute)
    {
    }
    ~GLMoviePresentation()
    {
        if (Array)
            Texture.DeleteTexture(Array);
    }

    void Configure(const RendererSettings &settings, bool compute,
                   const TexcacheOpenGLLoader::SharedScalePrograms& sharedPrograms = {})
    {
        const auto algorithm = RendererSettings::SupportedScaleAlgorithm(
            RendererSettings::CutsceneAlgorithm(RendererSettings::ResolveCutsceneScaler(
                settings.CutsceneScaler, settings.WholeScene2D.Algorithm)), GLAD_GL_VERSION_4_3);
        const bool filtered = settings.TextureFilter.Filtered();
        const int format = !compute && settings.ReadableTextureCache ? outputFmt_RGBA8 : outputFmt_RGB6A5;
        const bool modeChanged = Detector.Configure(settings.CutsceneTextures);
        Direct.SetSharedScalePrograms(sharedPrograms);
        Sub.SetSharedScalePrograms(sharedPrograms);
        Texture.SetSharedScalePrograms(sharedPrograms);
        if (!modeChanged && Scale == settings.ScaleFactor && algorithm == Direct.ScalingAlgorithm() &&
            filtered == Texture.FilterableSamplingEnabled() && format == Texture.PreferredOutputFormat())
            return;
        if (Array)
            Texture.DeleteTexture(Array);
        Array = 0;
        Scale = settings.ScaleFactor;
        Direct.SetScalingAlgorithm(algorithm);
        Sub.SetScalingAlgorithm(algorithm);
        Texture.SetScalingAlgorithm(algorithm);
        Texture.SetPreferredOutputFormat(format);
        Texture.SetFilterableSampling(filtered);
        Reset();
    }
    void Reset()
    {
        Detector.Reset();
        TextureGeneration = 0;
        for (auto& surface : DisplaySurfaces)
            surface.result = 0;
    }
    GLuint Display(MoviePicture p, u32 frame, int bank = -1, bool sub = false, const char *route = nullptr)
    {
        auto& surface = DisplaySurfaces[sub ? 1 : 0];
        const bool resized = surface.width != p.width || surface.height != p.height;
        bool build = false;
        if (!surface.result || resized || surface.generation != p.generation || surface.source != bank)
        {
            // Direct scanout and converted frames have independent generation counters.
            // At a handoff the new source can contain the pixels already on screen.
            build = Convert(p, true, surface.rgba) || !surface.result || resized;
            if (build && !(sub ? Sub : Direct).ProcessTextureGPUScaleToTexture(
                    p.width, p.height, Scale, surface.rgba.data(), surface.result))
            {
                surface.result = 0;
                return 0;
            }
            surface.generation = p.generation;
            surface.source = bank;
            surface.width = p.width;
            surface.height = p.height;
        }
        Record(route ? route : (bank < 0 ? "display" : sub ? "bitmap-b" : "bitmap-a"), frame, p, build);
        return surface.result;
    }
    GLuint Polygon(MoviePicture p, u32 frame)
    {
        const bool build = TextureGeneration != p.generation || !Array;
        if (build)
        {
            GLint previous;
            glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &previous);
            if (!Array || Width != p.width || Height != p.height)
            {
                if (Array)
                {
                    if (GLuint(previous) == Array)
                        previous = 0;
                    Texture.DeleteTexture(Array);
                }
                Width = p.width;
                Height = p.height;
                Array = Texture.GenerateTexture(Width * Scale, Height * Scale, 1, Scale);
            }
            Convert(p, false, RGBA);
            const bool ok = Texture.ProcessTextureGPUScaleToCacheLayer(
                Width, Height, Scale, RGBA.data(), Texture.PreferredOutputFormat(),
                p.rgba888 ? RGB6RepackPolicy::PreserveExpandedRGB6 : RGB6RepackPolicy::NativeRGB5Expansion, true, Array, 0);
            Texture.FlushPendingMipmaps();
            glBindTexture(GL_TEXTURE_2D_ARRAY, GLuint(previous));
            if (!ok)
            {
                TextureGeneration = 0;
                return 0;
            }
            TextureGeneration = p.generation;
        }
        Record("polygon", frame, p, build);
        return Array;
    }

  private:
    static bool Convert(MoviePicture p, bool opaque, std::vector<u32>& rgba)
    {
        if (p.rgba888)
        {
            const auto count = p.width * p.height;
            if (rgba.size() == count && std::equal(rgba.begin(), rgba.end(), p.rgba888)) return false;
            rgba.assign(p.rgba888, p.rgba888 + count);
            return true;
        }
        bool changed = false;
        rgba.resize(p.width * p.height);
        for (size_t i = 0; i < rgba.size(); ++i)
        {
            const u32 c = p.pixels[i];
            const u32 rgb = ((c & 31) << 3) | ((c & 0x3e0) << 6) | ((c & 0x7c00) << 9);
            const u32 pixel = rgb | (opaque ? 0 : ((rgb >> 5) & 0x070707)) | ((opaque || (c & 0x8000)) ? 0xff000000u : 0);
            changed |= rgba[i] != pixel;
            rgba[i] = pixel;
        }
        return changed;
    }
    void Record(const char *route, u32 frame, MoviePicture p, bool build) const
    {
        if (Trace)
            std::fprintf(stderr, "movie-scale %s %u %ux%u %llu %s\n", route, frame, p.width, p.height,
                         (unsigned long long)p.generation, build ? "build" : "reuse");
    }
    const bool Trace = std::getenv("MELONDS_MOVIE_TRACE") != nullptr;
    TexcacheOpenGLLoader Direct, Sub, Texture;
    std::vector<u32> RGBA;
    struct DisplaySurface {
        std::vector<u32> rgba;
        GLuint result = 0;
        u64 generation = 0;
        int source = -1;
        u32 width = 0, height = 0;
    } DisplaySurfaces[2];
    GLuint Array = 0;
    u32 Width = 0, Height = 0;
    int Scale = 0;
    u64 TextureGeneration = 0;
};
} // namespace melonDS
