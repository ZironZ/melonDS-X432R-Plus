#ifndef GPU3D_TEXCACHEOPENGL
#define GPU3D_TEXCACHEOPENGL

#include "GLReconstructionPrograms.h"
#include "GPU3D_Texcache.h"
#include "GPU3D_TextureScaleRegion.h"
#include "OpenGLSupport.h"
#include "RendererSettings.h"

#include <array>
#include <string>
#include <vector>

namespace melonDS
{

template <typename, typename>
class Texcache;

class TexcacheOpenGLLoader
{
public:
    TexcacheOpenGLLoader(bool compute) : IsCompute(compute), PreferredOutput(outputFmt_RGB6A5) {}
    ~TexcacheOpenGLLoader();

    // Logical bytes of intermediate GL textures, excluding finished layers.
    struct WorkspaceStats
    {
        u64 ActiveBytes = 0, IdleBytes = 0, PeakBytes = 0;
        u64 Created = 0, Reused = 0, Released = 0, Failed = 0;
    };
    const WorkspaceStats& GetWorkspaceStats() const { return ScratchStats; }
    void AdvanceWorkspaceFrame();
    void ReleaseWorkspaces();

    GLuint GenerateTexture(u32 width, u32 height, u32 layers, u32 scaleFactor);
    void UploadTexture(GLuint handle, u32 width, u32 height, u32 layer, const void* data);
    void UploadTextureLevel(GLuint handle, u32 width, u32 height, u32 layer, u32 level, const void* data);
    void DeleteTexture(GLuint handle);
    void FlushPendingMipmaps();
    int PreferredOutputFormat() const { return PreferredOutput; }
    bool SetPreferredOutputFormat(int outputFmt)
    {
        if (PreferredOutput == outputFmt)
            return false;
        PreferredOutput = outputFmt;
        return true;
    }
    bool NeedsSingleLayerMips() const
    {
        // Classic uses mutable arrays, which cannot expose texture views.
        return !IsCompute && FilterableSampling && (FilterableMipAlphaHandling || SourceMipScaling);
    }
    bool FilterableSamplingEnabled() const { return FilterableSampling; }
    bool SetFilterableSampling(bool enabled)
    {
        if (FilterableSampling == enabled)
            return false;
        FilterableSampling = enabled;
        return true;
    }
    bool UseFilterableMipAlphaHandling() const { return FilterableMipAlphaHandling; }
    bool SetFilterableMipAlphaHandling(bool enabled)
    {
        if (FilterableMipAlphaHandling == enabled)
            return false;
        FilterableMipAlphaHandling = enabled;
        return true;
    }
    bool UseFilterableMipTopologyHandling() const { return FilterableMipTopologyHandling; }
    bool SetFilterableMipTopologyHandling(bool enabled)
    {
        if (FilterableMipTopologyHandling == enabled)
            return false;
        FilterableMipTopologyHandling = enabled;
        return true;
    }
    bool UseFilterableMipSubrectHandling() const { return FilterableMipSubrectHandling; }
    bool SetFilterableMipSubrectHandling(bool enabled)
    {
        if (FilterableMipSubrectHandling == enabled)
            return false;
        FilterableMipSubrectHandling = enabled;
        return true;
    }
    bool SetNativeMipFloor(bool enabled)
    {
        if (NativeMipFloor == enabled)
            return false;
        NativeMipFloor = enabled;
        return true;
    }
    bool UseNativeMipFloor() const { return NativeMipFloor; }
    bool SetSourceMipScaling(bool enabled)
    {
        if (SourceMipScaling == enabled)
            return false;
        SourceMipScaling = enabled;
        return true;
    }
    bool UseSourceMipScaling() const { return SourceMipScaling; }
    u32 FilterableMipMinDimension() const
    {
        return RendererSettings::GetTextureFilterMipMinDimension(FilterableMipDepth);
    }
    bool SetFilterableMipDepth(RendererSettings::TextureFilterMipDepth mipDepth)
    {
        if (FilterableMipDepth == mipDepth)
            return false;
        FilterableMipDepth = mipDepth;
        return true;
    }
    RendererSettings::GLScaleAlgorithm ScalingAlgorithm() const { return ScaleAlgorithm; }
    bool SetScalingAlgorithm(RendererSettings::GLScaleAlgorithm algorithm)
    {
        if (ScaleAlgorithm == algorithm)
            return false;
        ScaleAlgorithm = algorithm;
        return true;
    }
    bool SetQualityAlphaHandling(bool qualityAlphaHandling)
    {
        if (QualityAlphaHandling == qualityAlphaHandling)
            return false;
        QualityAlphaHandling = qualityAlphaHandling;
        return true;
    }
    bool UseQualityAlphaHandling() const { return QualityAlphaHandling; }
    bool SetAlpha(RendererSettings::TextureAlpha alpha)
    {
        if (Alpha == alpha) return false;
        Alpha = alpha;
        return true;
    }
    RendererSettings::TextureAlpha AlphaAlgorithm() const { return Alpha; }
    bool SetLegacyAlphaHandling(bool legacyAlphaHandling)
    {
        if (LegacyAlphaHandling == legacyAlphaHandling)
            return false;
        LegacyAlphaHandling = legacyAlphaHandling;
        return true;
    }
    bool UseLegacyAlphaHandling() const { return LegacyAlphaHandling; }
    // edgeBounds opts into a partial result for an edge-extended, bounds-keyed
    // variant. Only its sampling region is guaranteed complete. Readbacks and
    // consumers of the whole sheet must omit it. restrictedScale reports use.
    bool ProcessTextureGPUScaleToTexture(u32 width, u32 height, u32 scaleFactor, const u32* sourceRGBA, GLuint& outputTexture,
                                         const TextureSamplingBounds* edgeBounds = nullptr, bool* restrictedScale = nullptr);
    bool ProcessTextureGPUScaleToCacheLayer(u32 width, u32 height, u32 scaleFactor, const u32* sourceRGBA,
                                            int outputFmt, RGB6RepackPolicy repackPolicy,
                                            bool binaryAlpha,
                                            GLuint targetArrayTexture, u32 targetLayer,
                                            std::vector<u32>* outputPreviewRGBA = nullptr,
                                            bool alphaAwareMipChain = false,
                                            bool allowFilterableBinaryAlphaDefaultMips = false,
                                            bool preserveTransparentRGB = false,
                                            const TextureSamplingBounds* edgeBounds = nullptr,
                                            bool* restrictedScale = nullptr);
    struct SharedScalePrograms
    {
        GLuint Spline36 = 0;
        GLuint RGBAToYUVA = 0;
        GLuint ArtCNNYUVAToRGBA2x = 0;
        GLuint AlphaReplace = 0;
        GLuint MidpointAlpha = 0;
        GLuint XBRZPreprocess = 0;
        GLuint XBRZFreescale = 0;
        GLReconstructionPrograms* Reconstruction = nullptr;
    };

    bool ProcessTextureGPUScale(u32 width, u32 height, u32 scaleFactor, const u32* sourceRGBA, std::vector<u32>& outputRGBA);
    void SetSharedScalePrograms(const SharedScalePrograms& shared);
    bool ReadTextureLayerPreviewRGBA8(GLuint sourceArrayTexture, u32 layer, u32 width, u32 height,
                                      int outputFmt, std::vector<u32>& outputRGBA);

private:
    OpenGL::UniformLocations Uniforms;
    int ArtCNNModelIndex() const;
    int CuNNyModelIndex() const;
    struct ScaleProgram
    {
        GLuint Id = 0;
        bool Owned = true;
        bool Failed = false;
        void Borrow(GLuint shared)
        {
            if (Id && Owned)
                glDeleteProgram(Id);
            Id = shared;
            Owned = shared == 0;
            Failed = false;
        }
        bool Ensure(const char* name, const char* fragment, const char* secondSampler = nullptr);
    };
    bool EnsureScalePrograms();
    bool EnsureRepackProgram();
    bool EnsureArtCNNComputePrograms();
    bool EnsureCuNNyPrograms();
    bool EnsureNNEDI3ComputePrograms();
    bool EnsureArtCNNBuffers();
    bool EnsureArtCNNTextures(u32 width, u32 height, u32 scaleFactor);
    bool EnsureScratch(GLuint& texture, GLenum format, u32 width, u32 height);
    void SelectWorkspace(u32 width, u32 height, u32 scale);
    void DeleteArtCNNResources();
    std::string BuildTexcacheRepackShaderSource(bool filterable) const;
    void RenderFullscreenPass(GLuint shader, GLuint outputTex, int width, int height, GLuint source0, GLuint source1,
                          GLuint source2 = 0);
    void RenderSpline36(GLuint sourceTex, GLuint targetTex, int width, int height, float sourceShiftX = 0.0f, float sourceShiftY = 0.0f,
                        bool boundedAlpha = false, bool bilinearAlpha = false);
    void RenderXBRZ(GLuint sourceTex, GLuint targetTex, int width, int height, u32 scaleFactor,
                    bool bilinearAlpha = false);
    void RenderMidpointAlphaReplace(GLuint colorTex, GLuint alphaTex, GLuint targetTex, int width, int height);
    void RenderAlphaReplace(GLuint colorTex, GLuint alphaTex, GLuint targetTex, int width, int height);
    void RenderArtCNNComputePass(GLuint shader, GLuint targetTex, int pass, int nativeWidth, int nativeHeight);
    void RenderNNEDI3ComputePass(GLuint shader, GLuint sourceTex, GLuint targetTex,
                                 int sourceWidth, int sourceHeight, const TextureScaleRegion& region,
                                 bool predictAlpha, bool alphaOnly);
    bool RenderNNEDI3AtScale(GLuint source, GLuint target, int width, int height, int scale,
                            const TextureScaleRegion& region, bool predictAlpha, bool alphaOnly);
    void RenderCuNNyComputePass(GLuint shader, GLuint sourceTex, GLuint baseTex, GLuint targetTex,
                                int sourceWidth, int sourceHeight, int nativeWidth, int nativeHeight,
                                const TextureScaleRegion& region);
    bool RenderCuNNy2x(int modelIndex, GLuint sourceBaseTex, GLuint targetTex, int width, int height,
                       const TextureScaleRegion& region);
    void RenderAlphaAwareMipLevel(GLuint sourceTex, GLuint targetTex,
                                  int sourceWidth, int sourceHeight, int targetWidth, int targetHeight);
    bool ReadScaledTextureRGBA8(GLuint sourceTex, u32 width, u32 height, std::vector<u32>& outputRGBA);
    void QueueMipmapGeneration(GLuint handle, u32 layer);
    void CancelMipmapGeneration(GLuint handle, u32 layer);
    void RenderArtCNNRepackToArrayLayer(GLuint sourceTex, GLuint targetArrayTexture, u32 targetLayer,
                                        u32 mipLevel, int width, int height, int outputFmt,
                                        RGB6RepackPolicy repackPolicy, bool binaryAlpha,
                                        bool queueMipmapGeneration, bool preserveTransparentRGB = false);
    bool RenderGPUAlphaAwareMipChain(GLuint level0Texture, GLuint targetArrayTexture, u32 targetLayer,
                                     u32 width, u32 height, u32 scaleFactor, int outputFmt,
                                     RGB6RepackPolicy repackPolicy,
                                     bool preserveTransparentRGB);
    bool ReadTextureArrayLayerPreviewRGBA8(GLuint sourceArrayTexture, u32 layer, u32 width, u32 height,
                                           int outputFmt, std::vector<u32>& outputRGBA);

    bool IsCompute;
    int PreferredOutput;
    bool FilterableSampling = false;
    bool FilterableMipAlphaHandling = false;
    bool FilterableMipTopologyHandling = false;
    bool FilterableMipSubrectHandling = false;
    bool NativeMipFloor = false;
    bool SourceMipScaling = false;
    RendererSettings::TextureFilterMipDepth FilterableMipDepth = RendererSettings::TextureFilterMipDepth::Full;
    RendererSettings::GLScaleAlgorithm ScaleAlgorithm = RendererSettings::GLScaleAlgorithm::Spline36;
    bool LegacyAlphaHandling = false;
    bool QualityAlphaHandling = false;
    RendererSettings::TextureAlpha Alpha = RendererSettings::TextureAlpha::Bilinear;
    std::array<bool, RendererSettings::GLArtCNNModelCount> ArtCNNComputeProgramsReady {};
    std::array<bool, RendererSettings::GLArtCNNModelCount> ArtCNNComputeProgramsFailed {};
    bool CuNNyProgramsReady = false;
    bool CuNNyProgramsFailed = false;
    bool NNEDI3ComputeProgramsReady = false;
    bool NNEDI3ComputeProgramsFailed = false;
    GLReconstructionPrograms* SharedReconstruction = nullptr;

    GLuint FullscreenPassVBO = 0;
    GLuint FullscreenPassVAO = 0;
    GLuint ArtCNNOutputFB = 0;

    ScaleProgram RGBAToYUVAShader;
    ScaleProgram ArtCNNRepackShader;
    ScaleProgram ArtCNNRepackFilterableShader;
    GLuint ArtCNNConvShaders[RendererSettings::GLArtCNNModelCount][7] {};
    GLuint ArtCNNDepthToSpaceShaders[RendererSettings::GLArtCNNModelCount] {};
    ScaleProgram Spline36Shader;
    ScaleProgram ArtCNNYUVAToRGBA2xShader;
    ScaleProgram AlphaReplaceShader;
    ScaleProgram MidpointAlphaShader;
    ScaleProgram AlphaAwareMipShader;
    GLuint NNEDI3VerticalComputeShader = 0;
    GLuint NNEDI3HorizontalComputeShader = 0;
    ScaleProgram XBRZPreprocessShader;
    ScaleProgram XBRZFreescaleShader;
    GLuint CuNNyInShaders[RendererSettings::GLCuNNyModelCount] {};
    GLuint CuNNyConvShaders[RendererSettings::GLCuNNyModelCount][RendererSettings::GLCuNNyMaxConvPasses] {};
    GLuint CuNNyOutShaders[RendererSettings::GLCuNNyModelCount] {};

    struct ScaleWorkspace
    {
        u32 Width = 0, Height = 0, Scale = 0;
        u64 Bytes = 0, LastUse = 0;
        GLuint Source = 0, YUV = 0, Conv0 = 0, Conv1 = 0, Conv2 = 0, Packed = 0;
        GLuint Vertical = 0, Vertical4x = 0, Luma2x = 0, Luma4x = 0;
        GLuint YUVA2x = 0, RGBA2x = 0, AlphaOutput = 0, ColorOutput = 0;
        GLuint Output = 0, XBRZInfo = 0;
        GLuint CuNNy[2] = {};
        std::array<GLuint, 16> Mips{};
    };
    void DestroyWorkspace(ScaleWorkspace& workspace);
    ScaleWorkspace Work;
    std::vector<ScaleWorkspace> Idle;
    WorkspaceStats ScratchStats;
    u64 ScratchFrame = 0;
    std::vector<std::pair<GLuint,u32>> PendingMipmapTextures;

};

using TexcacheOpenGL = Texcache<TexcacheOpenGLLoader, GLuint>;

}

#endif
