#include "GPU3D_TexcacheOpenGL.h"
#include "GPU3D_TextureMipPolicy.h"
#include "TextureReconstructionRules.h"
#include "OpenGL_shaders/2DAlphaReplaceFS.h"
#include "OpenGL_shaders/2DMidpointAlphaFS.h"
#include "OpenGL_shaders/3DAlphaAwareMipFS.h"
#include "OpenGL_shaders/3DTexcacheRepackFS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv0CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv1CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv2CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv3CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv4CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv5CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_Conv6CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16_DepthToSpaceCS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv0CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv1CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv2CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv3CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv4CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv5CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_Conv6CS.h"
#include "OpenGL_shaders/2DArtCNN_C4F16DN_DepthToSpaceCS.h"
#include "OpenGL_shaders/2DCuNNy4x32_InCS.h"
#include "OpenGL_shaders/2DCuNNy4x32_Conv1CS.h"
#include "OpenGL_shaders/2DCuNNy4x32_Conv2CS.h"
#include "OpenGL_shaders/2DCuNNy4x32_Conv3CS.h"
#include "OpenGL_shaders/2DCuNNy4x32_Conv4CS.h"
#include "OpenGL_shaders/2DCuNNy4x32_OutShuffleCS.h"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

extern const char* k2DNNEDI3_VerticalCS;
extern const char* k2DNNEDI3_HorizontalCS;

namespace melonDS
{
extern const char* k2DFullscreenPassVS;
extern const char* k2DRGBAToYUVAFS;
extern const char* k2DSpline36FS;
extern const char* k2DArtCNN_YUVAToRGBA2xFS;
extern const char* k2DXBRZ_PreprocessFS;
extern const char* k2DXBRZ_FreescaleFS;

namespace
{
int MipmapLevelCount(u32 width,u32 height,u32 minimum)
{
    return TextureMipmapLevelCount(width,height,minimum);
}

int NativeLimitedMipmapLevelCount(u32 width, u32 height, u32 scaleFactor, u32 minDimension)
{
    return TextureNativeMipmapLevelCount(width,height,scaleFactor,minDimension);
}

bool IsPowerOfTwo(u32 value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

const char* kArtCNNModelLabels[RendererSettings::GLArtCNNModelCount] = {
    "C4F16DN",
    "C4F16",
};

const char* kArtCNNConvShaderSources[RendererSettings::GLArtCNNModelCount][7] = {
    {
        ::k2DArtCNN_C4F16DN_Conv0CS,
        ::k2DArtCNN_C4F16DN_Conv1CS,
        ::k2DArtCNN_C4F16DN_Conv2CS,
        ::k2DArtCNN_C4F16DN_Conv3CS,
        ::k2DArtCNN_C4F16DN_Conv4CS,
        ::k2DArtCNN_C4F16DN_Conv5CS,
        ::k2DArtCNN_C4F16DN_Conv6CS,
    },
    {
        ::k2DArtCNN_C4F16_Conv0CS,
        ::k2DArtCNN_C4F16_Conv1CS,
        ::k2DArtCNN_C4F16_Conv2CS,
        ::k2DArtCNN_C4F16_Conv3CS,
        ::k2DArtCNN_C4F16_Conv4CS,
        ::k2DArtCNN_C4F16_Conv5CS,
        ::k2DArtCNN_C4F16_Conv6CS,
    },
};

const char* kArtCNNDepthToSpaceSources[RendererSettings::GLArtCNNModelCount] = {
    ::k2DArtCNN_C4F16DN_DepthToSpaceCS,
    ::k2DArtCNN_C4F16_DepthToSpaceCS,
};

const char* kCuNNyModelLabels[RendererSettings::GLCuNNyModelCount] = {
    "4x32",
};

struct CuNNyModelInfo
{
    const char* InShader;
    const char* ConvShaders[RendererSettings::GLCuNNyMaxConvPasses];
    const char* OutShader;
    int ConvPasses;
    int WorkScaleX;
    int WorkScaleY;
    int FinalWorkScaleX;
    int FinalWorkScaleY;
    bool RGB;
};

const CuNNyModelInfo kCuNNyModels[RendererSettings::GLCuNNyModelCount] = {
    {
        k2DCuNNy4x32_InCS,
        {
            k2DCuNNy4x32_Conv1CS,
            k2DCuNNy4x32_Conv2CS,
            k2DCuNNy4x32_Conv3CS,
            k2DCuNNy4x32_Conv4CS,
        },
        k2DCuNNy4x32_OutShuffleCS,
        4,
        4, 2,
        4, 2,
        true,
    },
};

void SetUniform1iIfPresent(GLuint shader, const char* name, GLint value)
{
    const GLint loc = glGetUniformLocation(shader, name);
    if (loc >= 0)
        glUniform1i(loc, value);
}

void SetUniform1fIfPresent(GLuint shader, const char* name, GLfloat value)
{
    const GLint loc = glGetUniformLocation(shader, name);
    if (loc >= 0)
        glUniform1f(loc, value);
}

void SetUniform4fIfPresent(GLuint shader, const char* name, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    const GLint loc = glGetUniformLocation(shader, name);
    if (loc >= 0)
        glUniform4f(loc, x, y, z, w);
}

constexpr const char* kCuNNyWorkSamplerUniforms[] = {
    "in_raw",
    "conv1_raw",
    "conv2_raw",
    "conv3_raw",
    "conv4_raw",
    "conv5_raw",
    "conv6_raw",
    "conv7_raw",
    "conv8_raw",
};

constexpr const char* kCuNNyMulUniforms[] = {
    "LUMA_mul",
    "MAIN_mul",
    "in_mul",
    "conv1_mul",
    "conv2_mul",
    "conv3_mul",
    "conv4_mul",
    "conv5_mul",
    "conv6_mul",
    "conv7_mul",
    "conv8_mul",
};

constexpr const char* kCuNNyWorkPointUniforms[] = {
    "in_pt",
    "conv1_pt",
    "conv2_pt",
    "conv3_pt",
    "conv4_pt",
    "conv5_pt",
    "conv6_pt",
    "conv7_pt",
    "conv8_pt",
};

void SetCuNNyProgramDefaults(GLuint shader)
{
    glUseProgram(shader);
    SetUniform1iIfPresent(shader, "LUMA_raw", 1);
    SetUniform1iIfPresent(shader, "MAIN_raw", 1);
    for (const char* name : kCuNNyWorkSamplerUniforms)
        SetUniform1iIfPresent(shader, name, 0);
    for (const char* name : kCuNNyMulUniforms)
        SetUniform4fIfPresent(shader, name, 1.0f, 1.0f, 1.0f, 1.0f);
}

constexpr const char* kArtCNNSamplerUniforms[] = {
    "LUMA_raw",
    "conv2d_raw",
    "conv2d_1_raw",
    "conv2d_2_raw",
    "conv2d_3_raw",
    "conv2d_4_raw",
    "conv2d_5_raw",
    "conv2d_6_raw",
};
constexpr int kArtCNNSamplerUniformCount = sizeof(kArtCNNSamplerUniforms) / sizeof(kArtCNNSamplerUniforms[0]);

constexpr const char* kArtCNNMulUniforms[] = {
    "LUMA_mul",
    "conv2d_mul",
    "conv2d_1_mul",
    "conv2d_2_mul",
    "conv2d_3_mul",
    "conv2d_4_mul",
    "conv2d_5_mul",
    "conv2d_6_mul",
};

void SetArtCNNComputeProgramDefaults(GLuint shader)
{
    glUseProgram(shader);
    for (int i = 0; i < (int)kArtCNNSamplerUniformCount; i++)
        SetUniform1iIfPresent(shader, kArtCNNSamplerUniforms[i], i);
    for (const char* name : kArtCNNMulUniforms)
        SetUniform1fIfPresent(shader, name, 1.0f);
}

void BindTextureUnit(int unit, GLuint texture)
{
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture);
}
}

TexcacheOpenGLLoader::~TexcacheOpenGLLoader()
{
    DeleteArtCNNResources();
}

GLuint TexcacheOpenGLLoader::GenerateTexture(u32 width, u32 height, u32 layers, u32 scaleFactor)
{
    GLuint texarray;
    glGenTextures(1, &texarray);
    glBindTexture(GL_TEXTURE_2D_ARRAY, texarray);
    const u32 minMipDimension = FilterableMipMinDimension();
    const int mipLevels = FilterableSampling
        ? ((NativeMipFloor || (SourceMipScaling && IsPowerOfTwo(scaleFactor))) && scaleFactor > 1
            ? NativeLimitedMipmapLevelCount(width, height, scaleFactor, minMipDimension)
            : MipmapLevelCount(width, height, minMipDimension))
        : 1;
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER,
                    FilterableSampling ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER,
                    FilterableSampling ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_BASE_LEVEL, 0);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, mipLevels - 1);

    const GLenum internalFormat = FilterableSampling ? GL_RGBA8 : GL_RGBA8UI;
    const GLenum uploadFormat = FilterableSampling ? GL_RGBA : GL_RGBA_INTEGER;

    if (IsCompute)
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, mipLevels, internalFormat, width, height, layers);
    else if (FilterableSampling)
    {
        u32 levelWidth = width;
        u32 levelHeight = height;
        for (int level = 0; level < mipLevels; level++)
        {
            glTexImage3D(GL_TEXTURE_2D_ARRAY, level, internalFormat, levelWidth, levelHeight, layers, 0,
                         uploadFormat, GL_UNSIGNED_BYTE, nullptr);
            levelWidth = std::max<u32>(1, levelWidth >> 1);
            levelHeight = std::max<u32>(1, levelHeight >> 1);
        }
    }
    else
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, internalFormat, width, height, layers, 0,
                     uploadFormat, GL_UNSIGNED_BYTE, nullptr);

    return texarray;
}

void TexcacheOpenGLLoader::UploadTexture(GLuint handle, u32 width, u32 height, u32 layer, const void* data)
{
    UploadTextureLevel(handle, width, height, layer, 0, data);
    QueueMipmapGeneration(handle, layer);
}

void TexcacheOpenGLLoader::UploadTextureLevel(GLuint handle, u32 width, u32 height, u32 layer, u32 level, const void* data)
{
    glBindTexture(GL_TEXTURE_2D_ARRAY, handle);
    if (level==0) CancelMipmapGeneration(handle,layer);
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY,
        level, 0, 0, layer,
        width, height, 1,
        FilterableSampling ? GL_RGBA : GL_RGBA_INTEGER,
        GL_UNSIGNED_BYTE, data);
}

void TexcacheOpenGLLoader::DeleteTexture(GLuint handle)
{
    PendingMipmapTextures.erase(
        std::remove_if(PendingMipmapTextures.begin(), PendingMipmapTextures.end(),
            [handle](const auto& item){return item.first==handle;}),
        PendingMipmapTextures.end());
    glDeleteTextures(1, &handle);
}

void TexcacheOpenGLLoader::CancelMipmapGeneration(GLuint handle, u32 layer)
{
    auto& pending=PendingMipmapTextures;
    if ((FilterableMipAlphaHandling || SourceMipScaling) && !pending.empty())
        pending.erase(std::remove(pending.begin(),pending.end(),std::make_pair(handle,layer)),pending.end());
}

void TexcacheOpenGLLoader::QueueMipmapGeneration(GLuint handle, u32 layer)
{
    if (!FilterableSampling || handle == 0) return;
    const auto item=std::make_pair(handle, (FilterableMipAlphaHandling || SourceMipScaling) ? layer : 0u);
    auto& pending=PendingMipmapTextures;
    if (std::find(pending.begin(),pending.end(),item)==pending.end())
        pending.push_back(item);
}

void TexcacheOpenGLLoader::FlushPendingMipmaps()
{
    if (!FilterableSampling || PendingMipmapTextures.empty())
    {
        PendingMipmapTextures.clear();
        return;
    }

    GLint prevActiveTexture = 0;
    GLint prevTextureArray = 0, prevTexture2D = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevTextureArray);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTexture2D);

    for (const auto& [handle,layer] : PendingMipmapTextures)
    {
        if (!glIsTexture(handle))
            continue;

        glBindTexture(GL_TEXTURE_2D_ARRAY, handle);
        if (!IsCompute || !(FilterableMipAlphaHandling || SourceMipScaling))
        {
            glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
            continue;
        }
        // Some drivers regenerate sibling levels even through a one-layer
        // texture view. Generate in independent storage and copy only this layer.
        GLint levels=0,width=0,height=0;
        glGetTexParameteriv(GL_TEXTURE_2D_ARRAY,GL_TEXTURE_IMMUTABLE_LEVELS,&levels);
        if (levels<2) continue;
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY,0,GL_TEXTURE_WIDTH,&width);
        glGetTexLevelParameteriv(GL_TEXTURE_2D_ARRAY,0,GL_TEXTURE_HEIGHT,&height);
        GLuint scratch;
        glGenTextures(1,&scratch);
        glBindTexture(GL_TEXTURE_2D,scratch);
        glTexStorage2D(GL_TEXTURE_2D,levels,GL_RGBA8,width,height);
        glCopyImageSubData(handle,GL_TEXTURE_2D_ARRAY,0,0,0,layer,
                           scratch,GL_TEXTURE_2D,0,0,0,0,width,height,1);
        glGenerateMipmap(GL_TEXTURE_2D);
        for (GLint level=1;level<levels;++level)
        {
            width=std::max(1,width/2);
            height=std::max(1,height/2);
            glCopyImageSubData(scratch,GL_TEXTURE_2D,level,0,0,0,
                               handle,GL_TEXTURE_2D_ARRAY,level,0,0,layer,width,height,1);
        }
        glDeleteTextures(1,&scratch);
    }
    glBindTexture(GL_TEXTURE_2D,GLuint(prevTexture2D));
    glBindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)prevTextureArray);
    glActiveTexture((GLenum)prevActiveTexture);
    PendingMipmapTextures.clear();
}

int TexcacheOpenGLLoader::ArtCNNModelIndex() const
{
    return RendererSettings::GetGLArtCNNModelIndex(ScaleAlgorithm);
}

int TexcacheOpenGLLoader::CuNNyModelIndex() const
{
    return RendererSettings::GetGLCuNNyModelIndex(ScaleAlgorithm);
}

std::string TexcacheOpenGLLoader::BuildTexcacheRepackShaderSource(bool filterable) const
{
    if (!filterable)
        return k3DTexcacheRepackFS;

    std::string source = k3DTexcacheRepackFS;
    // GLSL requires #version to precede every other preprocessor directive;
    // shader sources may carry license comments before it.
    const auto version = source.find("#version");
    if (version == std::string::npos)
        return "#define FILTERABLE_TEXTURE_CACHE\n" + source;

    auto pos = source.find('\n', version);
    if (pos == std::string::npos)
        return source + "\n#define FILTERABLE_TEXTURE_CACHE\n";

    pos += 1;
    source.insert(pos, "#define FILTERABLE_TEXTURE_CACHE\n");
    return source;
}

bool TexcacheOpenGLLoader::ScaleProgram::Ensure(const char* name, const char* fragment, const char* secondSampler)
{
    if (Id) return true;
    if (Failed) return false;
    if (!OpenGL::CompileVertexFragmentProgram(Id, k2DFullscreenPassVS, fragment, name,
            {{"vPosition", 0}}, {{"oColor", 0}}))
    {
        Failed = true;
        return false;
    }
    glUseProgram(Id);
    glUniform1i(glGetUniformLocation(Id, "Source"), 0);
    if (secondSampler)
        glUniform1i(glGetUniformLocation(Id, secondSampler), 1);
    return true;
}

bool TexcacheOpenGLLoader::EnsureScalePrograms()
{
    using RGB = RendererSettings::GLScaleAlgorithm;
    using TA = RendererSettings::TextureAlpha;

    // NNEDI3 resolves through Spline36. The other neural paths also use
    // Spline36 for chroma. Direct RGBA output needs no cache repack.
    const bool separateAlpha = !TextureReconstruction::ColorSuppliesAlpha(ScaleAlgorithm, Alpha);
    if ((ScaleAlgorithm != RGB::XBRZ || Alpha == TA::Spline36 || Alpha == TA::NNEDI3) &&
        !Spline36Shader.Ensure("3DSpline36Shader", k2DSpline36FS))
        return false;
    if ((ScaleAlgorithm == RGB::XBRZ || Alpha == TA::XBRZ) &&
        (!XBRZPreprocessShader.Ensure("3DXBRZPreprocessShader", k2DXBRZ_PreprocessFS) ||
         !XBRZFreescaleShader.Ensure("3DXBRZFreescaleShader", k2DXBRZ_FreescaleFS, "InfoTex")))
        return false;

    const bool cunny = RendererSettings::IsGLCuNNyAlgorithm(ScaleAlgorithm);
    const bool directRGB = cunny && kCuNNyModels[CuNNyModelIndex()].RGB;
    if (cunny || RendererSettings::IsGLArtCNNAlgorithm(ScaleAlgorithm))
    {
        if (!RGBAToYUVAShader.Ensure("3DRGBAToYUVAShader", k2DRGBAToYUVAFS))
            return false;
        if (!directRGB && !ArtCNNYUVAToRGBA2xShader.Id)
        {
            if (!ArtCNNYUVAToRGBA2xShader.Ensure("3DArtCNNYUVAToRGBA2xShader", k2DArtCNN_YUVAToRGBA2xFS, "artcnn_luma"))
                return false;
            glUniform1i(glGetUniformLocation(ArtCNNYUVAToRGBA2xShader.Id, "AlphaSource"), 2);
        }
    }
    if ((directRGB || (separateAlpha && Alpha != TA::Bilinear)) &&
        !AlphaReplaceShader.Ensure("3DAlphaReplaceShader", k2DAlphaReplaceFS, "AlphaSource"))
        return false;
    return !separateAlpha || Alpha != TA::Bilinear ||
           MidpointAlphaShader.Ensure("3DMidpointAlphaShader", k2DMidpointAlphaFS, "AlphaSource");
}

bool TexcacheOpenGLLoader::EnsureRepackProgram()
{
    auto& program = FilterableSampling ? ArtCNNRepackFilterableShader : ArtCNNRepackShader;
    if (program.Id || program.Failed) return program.Id != 0;
    const auto source = BuildTexcacheRepackShaderSource(FilterableSampling);
    return program.Ensure(FilterableSampling ? "3DArtCNNRepackFilterableShader" : "3DArtCNNRepackShader",
                          source.c_str());
}

bool TexcacheOpenGLLoader::EnsureArtCNNComputePrograms()
{
    const int model = ArtCNNModelIndex();
    if (SharedReconstruction)
        return SharedReconstruction->EnsureArtCNNComputePrograms(model);
    if (ArtCNNComputeProgramsReady[model])
        return true;
    if (ArtCNNComputeProgramsFailed[model])
        return false;

    {
        for (int pass = 0; pass < 7; pass++)
        {
            std::string shaderName = "3DArtCNN_" + std::string(kArtCNNModelLabels[model]) +
                                     "_Conv" + std::to_string(pass) + "ComputeShader";
            if (!OpenGL::CompileComputeProgram(ArtCNNConvShaders[model][pass],
                    kArtCNNConvShaderSources[model][pass],
                    shaderName.c_str()))
                goto fail;
            SetArtCNNComputeProgramDefaults(ArtCNNConvShaders[model][pass]);
        }

        std::string depthShaderName = "3DArtCNN_" + std::string(kArtCNNModelLabels[model]) +
                                      "_DepthToSpaceComputeShader";
        if (!OpenGL::CompileComputeProgram(ArtCNNDepthToSpaceShaders[model],
                kArtCNNDepthToSpaceSources[model],
                depthShaderName.c_str()))
            goto fail;
        SetArtCNNComputeProgramDefaults(ArtCNNDepthToSpaceShaders[model]);
    }

    ArtCNNComputeProgramsReady[model] = true;
    return true;

fail:
    ArtCNNComputeProgramsFailed[model] = true;
    return false;
}

bool TexcacheOpenGLLoader::EnsureNNEDI3ComputePrograms()
{
    if (SharedReconstruction)
        return SharedReconstruction->EnsureNNEDI3ComputePrograms();
    if (NNEDI3ComputeProgramsReady)
        return true;
    if (NNEDI3ComputeProgramsFailed)
        return false;

    if (!OpenGL::CompileComputeProgram(NNEDI3VerticalComputeShader,
            ::k2DNNEDI3_VerticalCS,
            "3DNNEDI3VerticalComputeShader"))
        goto fail;
    glUseProgram(NNEDI3VerticalComputeShader);
    SetUniform1iIfPresent(NNEDI3VerticalComputeShader, "Source", 0);

    if (!OpenGL::CompileComputeProgram(NNEDI3HorizontalComputeShader,
            ::k2DNNEDI3_HorizontalCS,
            "3DNNEDI3HorizontalComputeShader"))
        goto fail;
    glUseProgram(NNEDI3HorizontalComputeShader);
    SetUniform1iIfPresent(NNEDI3HorizontalComputeShader, "Source", 0);

    NNEDI3ComputeProgramsReady = true;
    return true;

fail:
    if (NNEDI3VerticalComputeShader != 0)
    {
        glDeleteProgram(NNEDI3VerticalComputeShader);
        NNEDI3VerticalComputeShader = 0;
    }
    if (NNEDI3HorizontalComputeShader != 0)
    {
        glDeleteProgram(NNEDI3HorizontalComputeShader);
        NNEDI3HorizontalComputeShader = 0;
    }
    NNEDI3ComputeProgramsFailed = true;
    return false;
}

bool TexcacheOpenGLLoader::EnsureCuNNyPrograms()
{
    if (SharedReconstruction)
        return SharedReconstruction->EnsureCuNNyPrograms();
    if (CuNNyProgramsReady)
        return true;
    if (CuNNyProgramsFailed)
        return false;

    for (int model = 0; model < RendererSettings::GLCuNNyModelCount; model++)
    {
        const CuNNyModelInfo& modelInfo = kCuNNyModels[model];
        std::string shaderName = "3DCuNNy_" + std::string(kCuNNyModelLabels[model]) + "_InShader";
        if (!OpenGL::CompileComputeProgram(CuNNyInShaders[model], modelInfo.InShader, shaderName.c_str()))
            goto fail;
        SetCuNNyProgramDefaults(CuNNyInShaders[model]);

        for (int pass = 0; pass < modelInfo.ConvPasses; pass++)
        {
            shaderName = "3DCuNNy_" + std::string(kCuNNyModelLabels[model]) +
                         "_Conv" + std::to_string(pass + 1) + "Shader";
            if (!OpenGL::CompileComputeProgram(CuNNyConvShaders[model][pass],
                    modelInfo.ConvShaders[pass], shaderName.c_str()))
                goto fail;
            SetCuNNyProgramDefaults(CuNNyConvShaders[model][pass]);
        }

        shaderName = "3DCuNNy_" + std::string(kCuNNyModelLabels[model]) + "_OutShuffleShader";
        if (!OpenGL::CompileComputeProgram(CuNNyOutShaders[model], modelInfo.OutShader, shaderName.c_str()))
            goto fail;
        SetCuNNyProgramDefaults(CuNNyOutShaders[model]);
    }

    CuNNyProgramsReady = true;
    return true;

fail:
    CuNNyProgramsFailed = true;
    return false;
}

bool TexcacheOpenGLLoader::EnsureArtCNNBuffers()
{
    if (ArtCNNOutputFB == 0)
        glGenFramebuffers(1, &ArtCNNOutputFB);

    if (FullscreenPassVBO == 0)
    {
        const float vertices[12] = {
            0.0f, 1.0f,
            1.0f, 0.0f,
            1.0f, 1.0f,
            0.0f, 1.0f,
            0.0f, 0.0f,
            1.0f, 0.0f,
        };

        glGenBuffers(1, &FullscreenPassVBO);
        glBindBuffer(GL_ARRAY_BUFFER, FullscreenPassVBO);
        glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    }

    if (FullscreenPassVAO == 0)
    {
        glGenVertexArrays(1, &FullscreenPassVAO);
        glBindVertexArray(FullscreenPassVAO);
        glBindBuffer(GL_ARRAY_BUFFER, FullscreenPassVBO);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
    }

    return true;
}

static void DeleteTextureIfNeeded(GLuint& tex)
{
    if (tex != 0)
    {
        glDeleteTextures(1, &tex);
        tex = 0;
    }
}

static void DeleteProgramIfNeeded(GLuint& program)
{
    if (program != 0)
    {
        glDeleteProgram(program);
        program = 0;
    }
}

bool TexcacheOpenGLLoader::EnsureScratch(GLuint& texture, GLenum format, u32 width, u32 height)
{
    if (texture) return true;
    glGenTextures(1, &texture);
    if (texture)
    {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, format, width, height, 0, GL_RGBA,
                     format == GL_RGBA8 ? GL_UNSIGNED_BYTE : GL_HALF_FLOAT, nullptr);
        GLint allocated = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &allocated);
        if (allocated > 0)
        {
            Work.Bytes += u64(width) * height * (format == GL_RGBA8 ? 4 : 8);
            ScratchStats.ActiveBytes = Work.Bytes;
            ScratchStats.PeakBytes = std::max(ScratchStats.PeakBytes, Work.Bytes + ScratchStats.IdleBytes);
            ++ScratchStats.Created;
            return true;
        }
        DeleteTextureIfNeeded(texture);
    }
    ++ScratchStats.Failed;
    // Give the live request priority over retained workspaces. One retry
    // only, since the idle list is empty on re-entry.
    if (Idle.empty()) return false;
    for (auto& set : Idle) DestroyWorkspace(set);
    Idle.clear();
    ScratchStats.IdleBytes = 0;
    return EnsureScratch(texture, format, width, height);
}

void TexcacheOpenGLLoader::DestroyWorkspace(ScaleWorkspace& set)
{
    const GLuint textures[] = {
        set.Source, set.YUV, set.Conv0, set.Conv1, set.Conv2, set.Packed,
        set.Vertical, set.Vertical4x, set.Luma2x, set.Luma4x, set.YUVA2x, set.RGBA2x,
        set.AlphaOutput, set.ColorOutput, set.Output, set.XBRZInfo, set.CuNNy[0], set.CuNNy[1]
    };
    glDeleteTextures(std::size(textures), textures);
    glDeleteTextures(set.Mips.size(), set.Mips.data());
    set = {};
    ++ScratchStats.Released;
}

void TexcacheOpenGLLoader::ReleaseWorkspaces()
{
    if (Work.Bytes) DestroyWorkspace(Work);
    for (auto& set : Idle) DestroyWorkspace(set);
    Idle.clear();
    ScratchStats.ActiveBytes = ScratchStats.IdleBytes = 0;
    // A framebuffer attachment may otherwise keep deleted storage alive.
    if (ArtCNNOutputFB) glDeleteFramebuffers(1, &ArtCNNOutputFB);
    ArtCNNOutputFB = 0;
}

void TexcacheOpenGLLoader::AdvanceWorkspaceFrame()
{
    constexpr u64 MaxIdleFrames = 120;
    ++ScratchFrame;
    if (Work.Bytes && ScratchFrame - Work.LastUse >= MaxIdleFrames)
        ReleaseWorkspaces();
    while (!Idle.empty() && ScratchFrame - Idle.front().LastUse >= MaxIdleFrames)
    {
        ScratchStats.IdleBytes -= Idle.front().Bytes;
        DestroyWorkspace(Idle.front());
        Idle.erase(Idle.begin());
    }
}

void TexcacheOpenGLLoader::SelectWorkspace(u32 width, u32 height, u32 scale)
{
    // Only the owning GL command stream consumes this scratch. Every pass
    // rewrites its input region before use, including hits in the idle list.
    constexpr u64 IdleBudget = 4 * 1024 * 1024;
    const auto matches = [&](const ScaleWorkspace& set) {
        return set.Width == width && set.Height == height && set.Scale == scale;
    };
    if (!matches(Work))
    {
        ScaleWorkspace next{};
        const auto found = std::find_if(Idle.begin(), Idle.end(), matches);
        if (found != Idle.end())
        {
            next = *found;
            ScratchStats.IdleBytes -= next.Bytes;
            Idle.erase(found);
            ++ScratchStats.Reused;
        }
        // Standalone loaders (e.g. movie surfaces) have no frame clock.
        // Keep only the active set there.
        if (Work.Bytes > IdleBudget || !ScratchFrame)
            DestroyWorkspace(Work);
        else if (Work.Bytes)
        {
            while (Idle.size() >= 16 || ScratchStats.IdleBytes + Work.Bytes > IdleBudget)
            {
                ScratchStats.IdleBytes -= Idle.front().Bytes;
                DestroyWorkspace(Idle.front());
                Idle.erase(Idle.begin());
            }
            ScratchStats.IdleBytes += Work.Bytes;
            Idle.push_back(Work);
        }
        Work = next;
        Work.Width = width;
        Work.Height = height;
        Work.Scale = scale;
        ScratchStats.ActiveBytes = Work.Bytes;
    }
    Work.LastUse = ScratchFrame;
}

static bool IsColorAttachmentEnum(GLint buffer)
{
    return buffer >= GL_COLOR_ATTACHMENT0 && buffer <= GL_COLOR_ATTACHMENT31;
}

bool TexcacheOpenGLLoader::EnsureArtCNNTextures(u32 width, u32 height, u32 scale)
{
    using Algorithm = RendererSettings::GLScaleAlgorithm;
    using TA = RendererSettings::TextureAlpha;
    SelectWorkspace(width, height, scale);
    const auto rgba = [&](GLuint& texture, u32 factor) {
        return EnsureScratch(texture, GL_RGBA8, width * factor, height * factor);
    };
    const auto half = [&](GLuint& texture, u32 x, u32 y) {
        return EnsureScratch(texture, GL_RGBA16F, width * x, height * y);
    };

    if (!rgba(Work.Source, 1) || !rgba(Work.Output, scale)) return false;
    if (!TextureReconstruction::ColorSuppliesAlpha(ScaleAlgorithm, Alpha))
    {
        if (!rgba(Work.ColorOutput, scale)) return false;
        if (Alpha != TA::Bilinear && !rgba(Work.AlphaOutput, scale)) return false;
    }
    if ((ScaleAlgorithm == Algorithm::XBRZ || Alpha == TA::XBRZ) && !rgba(Work.XBRZInfo, 1))
        return false;
    if (RendererSettings::IsGLNNEDI3Algorithm(ScaleAlgorithm) || Alpha == TA::NNEDI3)
    {
        if (!half(Work.Vertical, 1, 2) || !half(Work.Luma2x, 2, 2)) return false;
        if (scale >= 4 && (!half(Work.Vertical4x, 2, 4) || !half(Work.Luma4x, 4, 4))) return false;
    }
    if (RendererSettings::IsGLArtCNNAlgorithm(ScaleAlgorithm) ||
        RendererSettings::IsGLCuNNyAlgorithm(ScaleAlgorithm))
    {
        if (!half(Work.YUV, 1, 1) || !half(Work.YUVA2x, 2, 2) ||
            !half(Work.Luma2x, 2, 2) || (scale > 2 && !rgba(Work.RGBA2x, 2))) return false;
        if (RendererSettings::IsGLCuNNyAlgorithm(ScaleAlgorithm))
        {
            const auto& model = kCuNNyModels[CuNNyModelIndex()];
            return half(Work.CuNNy[0], model.WorkScaleX, model.WorkScaleY) &&
                   half(Work.CuNNy[1], model.WorkScaleX, model.WorkScaleY);
        }
        return half(Work.Conv0, 2, 2) && half(Work.Conv1, 2, 2) &&
               half(Work.Conv2, 2, 2) && half(Work.Packed, 1, 1);
    }
    return true;
}

void TexcacheOpenGLLoader::DeleteArtCNNResources()
{
    Uniforms.Clear();
    ReleaseWorkspaces();
    if (FullscreenPassVAO != 0)
    {
        glDeleteVertexArrays(1, &FullscreenPassVAO);
        FullscreenPassVAO = 0;
    }
    if (FullscreenPassVBO != 0)
    {
        glDeleteBuffers(1, &FullscreenPassVBO);
        FullscreenPassVBO = 0;
    }

    for (auto* program : {&RGBAToYUVAShader, &ArtCNNRepackShader, &ArtCNNRepackFilterableShader,
                          &Spline36Shader, &ArtCNNYUVAToRGBA2xShader, &AlphaReplaceShader,
                          &MidpointAlphaShader, &AlphaAwareMipShader, &XBRZPreprocessShader, &XBRZFreescaleShader})
    {
        if (program->Owned)
            DeleteProgramIfNeeded(program->Id);
        else
            program->Id = 0;
        program->Owned = true;
        program->Failed = false;
    }
    for (auto& model : ArtCNNConvShaders)
        for (auto& shader : model)
            DeleteProgramIfNeeded(shader);
    for (auto& shader : ArtCNNDepthToSpaceShaders)
        DeleteProgramIfNeeded(shader);

    for (int model = 0; model < RendererSettings::GLCuNNyModelCount; model++)
    {
        DeleteProgramIfNeeded(CuNNyInShaders[model]);
        for (int pass = 0; pass < RendererSettings::GLCuNNyMaxConvPasses; pass++)
            DeleteProgramIfNeeded(CuNNyConvShaders[model][pass]);
        DeleteProgramIfNeeded(CuNNyOutShaders[model]);
    }
    DeleteProgramIfNeeded(NNEDI3VerticalComputeShader);
    DeleteProgramIfNeeded(NNEDI3HorizontalComputeShader);

    ArtCNNComputeProgramsReady.fill(false);
    ArtCNNComputeProgramsFailed.fill(false);
    NNEDI3ComputeProgramsReady = false;
    NNEDI3ComputeProgramsFailed = false;
    CuNNyProgramsReady = false;
    CuNNyProgramsFailed = false;
    SharedReconstruction = nullptr;
}

void TexcacheOpenGLLoader::RenderFullscreenPass(GLuint shader, GLuint outputTex, int width, int height, GLuint source0, GLuint source1,
                                            GLuint source2)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ArtCNNOutputFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, outputTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(shader);
    GLint outputSizeLoc = Uniforms.Get(shader, "uOutputSize");
    if (outputSizeLoc >= 0)
        glUniform2f(outputSizeLoc, (float)width, (float)height);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, source0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, source1);

    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, source2);

    glBindBuffer(GL_ARRAY_BUFFER, FullscreenPassVBO);
    glBindVertexArray(FullscreenPassVAO);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void TexcacheOpenGLLoader::RenderSpline36(GLuint sourceTex, GLuint targetTex, int width, int height, float sourceShiftX, float sourceShiftY,
                                         bool boundedAlpha, bool bilinearAlpha)
{
    glUseProgram(Spline36Shader.Id);
    Uniforms.Set1i(Spline36Shader.Id, "uUseCoverageSource", 0);
    Uniforms.Set1i(Spline36Shader.Id, "uTransparentSourceAware", 0);
    Uniforms.Set1i(Spline36Shader.Id, "uResolvePremultipliedRGB", 0);
    Uniforms.Set1i(Spline36Shader.Id, "uBoundedCoverageAlpha", boundedAlpha);
    Uniforms.Set1i(Spline36Shader.Id, "uBilinearAlpha", bilinearAlpha);
    GLint sourceShiftLoc = Uniforms.Get(Spline36Shader.Id, "uSourceShift");
    if (sourceShiftLoc >= 0)
        glUniform2f(sourceShiftLoc, sourceShiftX, sourceShiftY);

    RenderFullscreenPass(Spline36Shader.Id, targetTex, width, height, sourceTex, 0);
}

void TexcacheOpenGLLoader::SetSharedScalePrograms(const SharedScalePrograms& shared)
{
    Uniforms.Clear();
    if (shared.Spline36) Spline36Shader.Borrow(shared.Spline36);
    if (shared.RGBAToYUVA) RGBAToYUVAShader.Borrow(shared.RGBAToYUVA);
    if (shared.ArtCNNYUVAToRGBA2x) ArtCNNYUVAToRGBA2xShader.Borrow(shared.ArtCNNYUVAToRGBA2x);
    if (shared.AlphaReplace) AlphaReplaceShader.Borrow(shared.AlphaReplace);
    if (shared.MidpointAlpha) MidpointAlphaShader.Borrow(shared.MidpointAlpha);
    if (shared.XBRZPreprocess) XBRZPreprocessShader.Borrow(shared.XBRZPreprocess);
    if (shared.XBRZFreescale) XBRZFreescaleShader.Borrow(shared.XBRZFreescale);
    SharedReconstruction = shared.Reconstruction;
}

void TexcacheOpenGLLoader::RenderXBRZ(GLuint sourceTex, GLuint targetTex, int width, int height, u32 scaleFactor,
                                     bool bilinearAlpha)
{
    RenderFullscreenPass(XBRZPreprocessShader.Id, Work.XBRZInfo, width, height, sourceTex, 0);
    glUseProgram(XBRZFreescaleShader.Id);
    Uniforms.Set1i(XBRZFreescaleShader.Id, "uBilinearAlpha", bilinearAlpha);
    RenderFullscreenPass(XBRZFreescaleShader.Id, targetTex, width * (int)scaleFactor, height * (int)scaleFactor, sourceTex, Work.XBRZInfo);
}

void TexcacheOpenGLLoader::RenderMidpointAlphaReplace(GLuint colorTex, GLuint alphaTex, GLuint targetTex, int width, int height)
{
    RenderFullscreenPass(MidpointAlphaShader.Id, targetTex, width, height, colorTex, alphaTex);
}

void TexcacheOpenGLLoader::RenderAlphaReplace(GLuint colorTex, GLuint alphaTex, GLuint targetTex, int width, int height)
{
    RenderFullscreenPass(AlphaReplaceShader.Id, targetTex, width, height, colorTex, alphaTex);
}

void TexcacheOpenGLLoader::RenderArtCNNComputePass(GLuint shader, GLuint targetTex, int pass,
                                                     int nativeWidth, int nativeHeight)
{
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(shader);
    SetArtCNNComputeSizeUniforms(Uniforms, shader, nativeWidth, nativeHeight);

    for (int unit = 0; unit < (int)kArtCNNSamplerUniformCount; unit++)
        BindTextureUnit(unit, 0);

    switch (pass)
    {
    case 0:
        BindTextureUnit(0, Work.YUV);
        break;
    case 1:
        BindTextureUnit(1, Work.Conv0);
        break;
    case 2:
        BindTextureUnit(2, Work.Conv1);
        break;
    case 3:
        BindTextureUnit(3, Work.Conv2);
        break;
    case 4:
        BindTextureUnit(4, Work.Conv1);
        break;
    case 5:
        BindTextureUnit(5, Work.Conv2);
        break;
    case 6:
        BindTextureUnit(1, Work.Conv0);
        BindTextureUnit(6, Work.Conv1);
        break;
    default:
        BindTextureUnit(7, Work.Packed);
        break;
    }

    glBindImageTexture(0, targetTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    const int dispatchWidth = (pass == 7) ? nativeWidth * 2 : nativeWidth;
    const int dispatchHeight = (pass == 7) ? nativeHeight * 2 : nativeHeight;
    glDispatchCompute((GLuint)((dispatchWidth + 7) / 8), (GLuint)((dispatchHeight + 7) / 8), 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                    GL_TEXTURE_FETCH_BARRIER_BIT |
                    GL_FRAMEBUFFER_BARRIER_BIT);
    glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glActiveTexture(GL_TEXTURE0);
}

void TexcacheOpenGLLoader::RenderNNEDI3ComputePass(GLuint shader, GLuint sourceTex, GLuint targetTex,
                                                   int sourceWidth, int sourceHeight, const TextureScaleRegion& region,
                                                   bool predictAlpha, bool alphaOnly)
{
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(shader);
    Uniforms.Set2i(shader, "uSrcSize", sourceWidth, sourceHeight);
    Uniforms.Set1i(shader, "uPredictAlpha", predictAlpha);
    Uniforms.Set1i(shader, "uAlphaOnly", alphaOnly);
    Uniforms.Set1i(shader, "uBoundedCoverageAlpha", predictAlpha);
    Uniforms.Set1i(shader, "uPremultiplyInput", false);
    const auto dispatch = region.Dispatch(sourceWidth, sourceHeight);
    Uniforms.Set2i(shader, "uWorkOrigin", dispatch.X, dispatch.Y);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTex);

    glBindImageTexture(0, targetTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glDispatchCompute(dispatch.GroupsX, dispatch.GroupsY, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                    GL_TEXTURE_FETCH_BARRIER_BIT |
                    GL_FRAMEBUFFER_BARRIER_BIT);
    glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glActiveTexture(GL_TEXTURE0);
}

bool TexcacheOpenGLLoader::RenderNNEDI3AtScale(GLuint source, GLuint target, int width, int height, int scale,
                                             const TextureScaleRegion& region, bool predictAlpha, bool alphaOnly)
{
    if (!EnsureNNEDI3ComputePrograms()) return false;
    const GLuint verticalShader = SharedReconstruction ? SharedReconstruction->NNEDI3Vertical() : NNEDI3VerticalComputeShader;
    const GLuint horizontalShader = SharedReconstruction ? SharedReconstruction->NNEDI3Horizontal() : NNEDI3HorizontalComputeShader;
    RenderNNEDI3ComputePass(verticalShader, source, Work.Vertical,
                            width, height, region, predictAlpha, alphaOnly);
    RenderNNEDI3ComputePass(horizontalShader, Work.Vertical, Work.Luma2x,
                            width, height * 2, region, predictAlpha, alphaOnly);
    if (scale >= 4)
    {
        RenderNNEDI3ComputePass(verticalShader, Work.Luma2x, Work.Vertical4x,
                                width * 2, height * 2, region, predictAlpha, alphaOnly);
        RenderNNEDI3ComputePass(horizontalShader, Work.Vertical4x, Work.Luma4x,
                                width * 2, height * 4, region, predictAlpha, alphaOnly);
        RenderSpline36(Work.Luma4x, target, width * scale, height * scale, -1.5f, -1.5f, predictAlpha);
    }
    else
        RenderSpline36(Work.Luma2x, target, width * scale, height * scale, -0.5f, -0.5f, predictAlpha);
    return true;
}

void TexcacheOpenGLLoader::RenderCuNNyComputePass(GLuint shader, GLuint sourceTex, GLuint baseTex, GLuint targetTex,
                                                  int sourceWidth, int sourceHeight,
                                                  int nativeWidth, int nativeHeight, const TextureScaleRegion& region)
{
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(shader);
    const auto dispatch = region.Dispatch(nativeWidth, nativeHeight);
    Uniforms.Set2i(shader, "uWorkOrigin", dispatch.X, dispatch.Y);
    Uniforms.Set2f(shader, "LUMA_size", (GLfloat)nativeWidth, (GLfloat)nativeHeight);
    Uniforms.Set2f(shader, "MAIN_size", (GLfloat)nativeWidth, (GLfloat)nativeHeight);
    Uniforms.Set2f(shader, "LUMA_pt", 1.0f / (GLfloat)nativeWidth, 1.0f / (GLfloat)nativeHeight);
    Uniforms.Set2f(shader, "MAIN_pt", 1.0f / (GLfloat)nativeWidth, 1.0f / (GLfloat)nativeHeight);
    for (const char* name : kCuNNyWorkPointUniforms)
        Uniforms.Set2f(shader, name, 1.0f / (GLfloat)sourceWidth, 1.0f / (GLfloat)sourceHeight);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, baseTex);
    GLint baseMinFilter = GL_NEAREST;
    GLint baseMagFilter = GL_NEAREST;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &baseMinFilter);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &baseMagFilter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    glBindImageTexture(0, targetTex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glDispatchCompute(dispatch.GroupsX, dispatch.GroupsY, 1);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                    GL_TEXTURE_FETCH_BARRIER_BIT |
                    GL_FRAMEBUFFER_BARRIER_BIT);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, baseTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, baseMinFilter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, baseMagFilter);
    glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
}

bool TexcacheOpenGLLoader::RenderCuNNy2x(int modelIndex, GLuint sourceBaseTex, GLuint targetTex,
                                         int width, int height, const TextureScaleRegion& region)
{
    if (modelIndex < 0 || modelIndex >= RendererSettings::GLCuNNyModelCount)
        return false;

    const CuNNyModelInfo& model = kCuNNyModels[modelIndex];
    int currentWidth = width * model.WorkScaleX;
    int currentHeight = height * model.WorkScaleY;

    const GLuint inShader = SharedReconstruction ? SharedReconstruction->CuNNyInput(modelIndex) : CuNNyInShaders[modelIndex];
    RenderCuNNyComputePass(inShader, sourceBaseTex, sourceBaseTex,
                           Work.CuNNy[0], width, height, width, height, region);

    GLuint currentTex = Work.CuNNy[0];
    int currentIndex = 0;
    for (int pass = 0; pass < model.ConvPasses; pass++)
    {
        const bool lastConv = pass == model.ConvPasses - 1;
        const int targetWidth = width * (lastConv ? model.FinalWorkScaleX : model.WorkScaleX);
        const int targetHeight = height * (lastConv ? model.FinalWorkScaleY : model.WorkScaleY);
        const int targetIndex = currentIndex == 0 ? 1 : 0;

        const GLuint convShader = SharedReconstruction ? SharedReconstruction->CuNNyConv(modelIndex, pass) : CuNNyConvShaders[modelIndex][pass];
        RenderCuNNyComputePass(convShader, currentTex, sourceBaseTex,
                               Work.CuNNy[targetIndex], currentWidth, currentHeight,
                               width, height, region);
        currentTex = Work.CuNNy[targetIndex];
        currentIndex = targetIndex;
        currentWidth = targetWidth;
        currentHeight = targetHeight;
    }

    const GLuint outShader = SharedReconstruction ? SharedReconstruction->CuNNyOutput(modelIndex) : CuNNyOutShaders[modelIndex];
    RenderCuNNyComputePass(outShader, currentTex, sourceBaseTex,
                           targetTex, currentWidth, currentHeight, width, height, region);
    return true;
}

void TexcacheOpenGLLoader::RenderAlphaAwareMipLevel(GLuint sourceTex, GLuint targetTex,
                                                    int sourceWidth, int sourceHeight,
                                                    int targetWidth, int targetHeight)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ArtCNNOutputFB);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, targetTex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, targetWidth, targetHeight);
    glDisable(GL_SCISSOR_TEST);

    glUseProgram(AlphaAwareMipShader.Id);
    glUniform2i(Uniforms.Get(AlphaAwareMipShader.Id, "uSourceSize"), sourceWidth, sourceHeight);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTex);

    glBindBuffer(GL_ARRAY_BUFFER, FullscreenPassVBO);
    glBindVertexArray(FullscreenPassVAO);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

bool TexcacheOpenGLLoader::ProcessTextureGPUScaleToTexture(u32 width, u32 height, u32 scaleFactor, const u32* sourceRGBA, GLuint& outputTexture,
                                                          const TextureSamplingBounds* edgeBounds, bool* restrictedScale)
{
    if (restrictedScale)
        *restrictedScale = false;
    if (scaleFactor <= 1 || width == 0 || height == 0)
        return false;

    // The prepared source remains full-sized. Only these local neural
    // pipelines have a bounded dependency footprint established here.
    // Bounds are part of the owning cache key; a wider request builds a
    // different variant synchronously, using the normal invalidation rules.
    const bool canRestrict = !FilterableSampling && !SourceMipScaling &&
        (ScaleAlgorithm == RendererSettings::GLScaleAlgorithm::NNEDI3 ||
         ScaleAlgorithm == RendererSettings::GLScaleAlgorithm::CuNNy4x32);
    const auto region = MakeTextureScaleRegion(width, height, canRestrict ? edgeBounds : nullptr);

    GLint prevDrawFramebuffer = 0;
    GLint prevReadFramebuffer = 0;
    GLint prevProgram = 0;
    GLint prevVAO = 0;
    GLint prevArrayBuffer = 0;
    GLint prevActiveTexture = 0;
    GLint prevTex0 = 0;
    GLint prevTex1 = 0;
    GLint prevTex2 = 0;
    GLint prevViewport[4] = {};
    GLint prevDrawBuffer = 0;
    GLint prevReadBuffer = 0;
    GLint maxDrawBuffers = 1;
    std::vector<GLenum> prevDrawBuffers;
    GLboolean prevDepthTest = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prevStencilTest = glIsEnabled(GL_STENCIL_TEST);
    GLboolean prevBlend = glIsEnabled(GL_BLEND);
    GLboolean prevScissor = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean prevDepthMask = GL_TRUE;
    GLboolean prevColorMask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};

    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFramebuffer);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFramebuffer);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVAO);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuffer);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    glGetIntegerv(GL_DRAW_BUFFER, &prevDrawBuffer);
    glGetIntegerv(GL_READ_BUFFER, &prevReadBuffer);
    glGetIntegerv(GL_MAX_DRAW_BUFFERS, &maxDrawBuffers);
    maxDrawBuffers = std::max(1, maxDrawBuffers);
    prevDrawBuffers.resize((size_t)maxDrawBuffers, GL_NONE);
    for (GLint i = 0; i < maxDrawBuffers; i++)
    {
        GLint drawBuffer = GL_NONE;
        glGetIntegerv(GL_DRAW_BUFFER0 + i, &drawBuffer);
        prevDrawBuffers[(size_t)i] = (GLenum)drawBuffer;
    }
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);
    glGetBooleani_v(GL_COLOR_WRITEMASK, 0, prevColorMask);

    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex0);
    glActiveTexture(GL_TEXTURE1);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex1);
    glActiveTexture(GL_TEXTURE2);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex2);
    glActiveTexture(prevActiveTexture);

    auto restoreState = [&]()
    {
        GLint restoreDrawFramebuffer = prevDrawFramebuffer;
        GLint restoreReadFramebuffer = prevReadFramebuffer;
        if (restoreDrawFramebuffer != 0 && !glIsFramebuffer((GLuint)restoreDrawFramebuffer))
            restoreDrawFramebuffer = 0;
        if (restoreReadFramebuffer != 0 && !glIsFramebuffer((GLuint)restoreReadFramebuffer))
            restoreReadFramebuffer = 0;

        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, restoreDrawFramebuffer);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, restoreReadFramebuffer);

        GLint restoreDrawBuffer = prevDrawBuffer;
        GLint restoreReadBuffer = prevReadBuffer;
        if (restoreDrawFramebuffer == 0 && IsColorAttachmentEnum(restoreDrawBuffer))
            restoreDrawBuffer = GL_BACK;
        if (restoreReadFramebuffer == 0 && IsColorAttachmentEnum(restoreReadBuffer))
            restoreReadBuffer = GL_BACK;

        if (restoreDrawFramebuffer == 0)
        {
            glDrawBuffer(restoreDrawBuffer);
        }
        else if (!prevDrawBuffers.empty())
        {
            glDrawBuffers((GLsizei)prevDrawBuffers.size(), prevDrawBuffers.data());
        }
        else
        {
            glDrawBuffer(restoreDrawBuffer);
        }
        glReadBuffer(restoreReadBuffer);
        glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
        if (prevDepthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if (prevStencilTest) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
        if (prevBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
        if (prevScissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        glDepthMask(prevDepthMask);
        glColorMaski(0, prevColorMask[0], prevColorMask[1], prevColorMask[2], prevColorMask[3]);
        glUseProgram((prevProgram != 0 && glIsProgram((GLuint)prevProgram)) ? prevProgram : 0);
        glBindVertexArray((prevVAO != 0 && glIsVertexArray((GLuint)prevVAO)) ? prevVAO : 0);
        glBindBuffer(GL_ARRAY_BUFFER, (prevArrayBuffer != 0 && glIsBuffer((GLuint)prevArrayBuffer)) ? prevArrayBuffer : 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, (prevTex0 != 0 && glIsTexture((GLuint)prevTex0)) ? prevTex0 : 0);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, (prevTex1 != 0 && glIsTexture((GLuint)prevTex1)) ? prevTex1 : 0);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, (prevTex2 != 0 && glIsTexture((GLuint)prevTex2)) ? prevTex2 : 0);
        glActiveTexture(prevActiveTexture);
    };

    if (!EnsureScalePrograms())
    {
        restoreState();
        return false;
    }
    if (!EnsureArtCNNBuffers())
    {
        restoreState();
        return false;
    }
    if (!EnsureArtCNNTextures(width, height, scaleFactor))
    {
        restoreState();
        return false;
    }

    glBindTexture(GL_TEXTURE_2D, Work.Source);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, sourceRGBA);

    using TA = RendererSettings::TextureAlpha;
    const bool nnediRGB = RendererSettings::IsGLNNEDI3Algorithm(ScaleAlgorithm);
    const bool combinedNNEDI = nnediRGB && Alpha == TA::NNEDI3;
    // Spline36/xBRZ can also finish Bilinear alpha while writing RGB, avoiding
    // an intermediate scaled RGBA8 texture and a separate replacement pass.
    const bool rgbSuppliesAlpha = TextureReconstruction::ColorSuppliesAlpha(ScaleAlgorithm,Alpha);
    const GLuint colorTarget = rgbSuppliesAlpha ? Work.Output : Work.ColorOutput;

    if (ScaleAlgorithm == RendererSettings::GLScaleAlgorithm::Spline36)
        RenderSpline36(Work.Source, colorTarget, width * scaleFactor, height * scaleFactor,
                       0.0f, 0.0f, false, Alpha == TA::Bilinear);
    else if (ScaleAlgorithm == RendererSettings::GLScaleAlgorithm::XBRZ)
        RenderXBRZ(Work.Source, colorTarget, width, height, scaleFactor, Alpha == TA::Bilinear);
    else if (nnediRGB)
    {
        // Predict RGB and bounded alpha together when both use NNEDI3.
        // Other alpha choices do not pay for unused neural alpha prediction.
        if (!RenderNNEDI3AtScale(Work.Source, colorTarget, width, height, scaleFactor,
                                 region, combinedNNEDI, false))
        {
            restoreState();
            return false;
        }
    }
    else
    {
        RenderFullscreenPass(RGBAToYUVAShader.Id, Work.YUV, width, height, Work.Source, 0);
        RenderSpline36(Work.YUV, Work.YUVA2x, width * 2, height * 2);
        const GLuint rgba2xTarget = scaleFactor == 2 ? colorTarget : Work.RGBA2x;
        GLuint sourceLuma = Work.Luma2x;
        bool directRGB = false;
        if (RendererSettings::IsGLCuNNyAlgorithm(ScaleAlgorithm))
        {
            if (!EnsureCuNNyPrograms()) { restoreState(); return false; }
            const int model = CuNNyModelIndex();
            directRGB = kCuNNyModels[model].RGB;
            if (!RenderCuNNy2x(model, directRGB ? Work.Source : Work.YUV,
                               Work.Luma2x, width, height, region))
            { restoreState(); return false; }
        }
        else
        {
            const int model = ArtCNNModelIndex();
            if (!EnsureArtCNNComputePrograms()) { restoreState(); return false; }
            const auto convShader = [&](int pass) {
                return SharedReconstruction ? SharedReconstruction->ArtCNNConv(model, pass) : ArtCNNConvShaders[model][pass];
            };
            const GLuint depthShader = SharedReconstruction ? SharedReconstruction->ArtCNNDepthToSpace(model) : ArtCNNDepthToSpaceShaders[model];
            RenderArtCNNComputePass(convShader(0), Work.Conv0, 0, width, height);
            RenderArtCNNComputePass(convShader(1), Work.Conv1, 1, width, height);
            RenderArtCNNComputePass(convShader(2), Work.Conv2, 2, width, height);
            RenderArtCNNComputePass(convShader(3), Work.Conv1, 3, width, height);
            RenderArtCNNComputePass(convShader(4), Work.Conv2, 4, width, height);
            RenderArtCNNComputePass(convShader(5), Work.Conv1, 5, width, height);
            RenderArtCNNComputePass(convShader(6), Work.Packed, 6, width, height);
            RenderArtCNNComputePass(depthShader, Work.Luma2x, 7, width, height);
        }
        if (directRGB)
            RenderAlphaReplace(sourceLuma, Work.YUVA2x, rgba2xTarget, width * 2, height * 2);
        else
        {
            glUseProgram(ArtCNNYUVAToRGBA2xShader.Id);
            Uniforms.Set1i(ArtCNNYUVAToRGBA2xShader.Id, "uUseAlphaSource", 0);
            RenderFullscreenPass(ArtCNNYUVAToRGBA2xShader.Id, rgba2xTarget, width * 2, height * 2,
                                 Work.YUVA2x, sourceLuma, 0);
        }
        if (scaleFactor > 2)
            RenderSpline36(Work.RGBA2x, colorTarget, width * scaleFactor, height * scaleFactor);
    }

    // One alpha selection for every RGB algorithm. RGB padding and the final
    // cache's cutout/material-alpha conversion remain separate policies.
    if (!rgbSuppliesAlpha)
    {
        if (Alpha == TA::Bilinear)
            RenderMidpointAlphaReplace(colorTarget, Work.Source, Work.Output,
                                       width * scaleFactor, height * scaleFactor);
        else
        {
            const GLuint alphaTarget = Work.AlphaOutput;
            if (Alpha == TA::XBRZ)
                RenderXBRZ(Work.Source, alphaTarget, width, height, scaleFactor);
            else if (Alpha == TA::Spline36)
                RenderSpline36(Work.Source, alphaTarget, width * scaleFactor, height * scaleFactor);
            else if (!RenderNNEDI3AtScale(Work.Source, alphaTarget, width, height, scaleFactor,
                                          region, true, true))
            { restoreState(); return false; }
            RenderAlphaReplace(colorTarget, alphaTarget, Work.Output,
                               width * scaleFactor, height * scaleFactor);
        }
    }

    outputTexture = Work.Output;
    if (restrictedScale)
        *restrictedScale = region.Restricted();
    restoreState();
    return true;
}

bool TexcacheOpenGLLoader::ReadScaledTextureRGBA8(GLuint sourceTex, u32 width, u32 height, std::vector<u32>& outputRGBA)
{
    if (sourceTex == 0 || ArtCNNOutputFB == 0)
        return false;

    GLint prevReadFramebuffer = 0;
    GLint prevReadBuffer = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFramebuffer);
    glGetIntegerv(GL_READ_BUFFER, &prevReadBuffer);

    outputRGBA.resize(static_cast<size_t>(width) * static_cast<size_t>(height));

    glBindFramebuffer(GL_READ_FRAMEBUFFER, ArtCNNOutputFB);
    glFramebufferTexture(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, sourceTex, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, outputRGBA.data());

    glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFramebuffer);
    glReadBuffer(prevReadBuffer);
    return true;
}

void TexcacheOpenGLLoader::RenderArtCNNRepackToArrayLayer(GLuint sourceTex, GLuint targetArrayTexture, u32 targetLayer,
                                                          u32 mipLevel, int width, int height, int outputFmt,
                                                          RGB6RepackPolicy repackPolicy, bool binaryAlpha,
                                                          bool queueMipmapGeneration,
                                                          bool preserveTransparentRGB)
{
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, ArtCNNOutputFB);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, targetArrayTexture,
                              (GLint)mipLevel, (GLint)targetLayer);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glColorMaski(0, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_FALSE);

    glViewport(0, 0, width, height);
    glDisable(GL_SCISSOR_TEST);

    GLuint repackShader = FilterableSampling ? ArtCNNRepackFilterableShader.Id : ArtCNNRepackShader.Id;
    glUseProgram(repackShader);
    glUniform1i(Uniforms.Get(repackShader, "uOutputFormat"), outputFmt);
    glUniform1i(Uniforms.Get(repackShader, "uBinaryAlpha"), binaryAlpha ? 1 : 0);
    glUniform1i(Uniforms.Get(repackShader, "uPreserveTransparentRGB"),
                preserveTransparentRGB ? 1 : 0);
    glUniform1i(Uniforms.Get(repackShader, "uRGB6RepackPolicy"), static_cast<GLint>(repackPolicy));

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sourceTex);

    glBindBuffer(GL_ARRAY_BUFFER, FullscreenPassVBO);
    glBindVertexArray(FullscreenPassVAO);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    if (queueMipmapGeneration)
        QueueMipmapGeneration(targetArrayTexture, targetLayer);
    else if (mipLevel==0)
        CancelMipmapGeneration(targetArrayTexture, targetLayer);
}

bool TexcacheOpenGLLoader::RenderGPUAlphaAwareMipChain(GLuint level0Texture, GLuint targetArrayTexture, u32 targetLayer,
                                                       u32 width, u32 height, u32 scaleFactor, int outputFmt,
                                                       RGB6RepackPolicy repackPolicy,
                                                       bool preserveTransparentRGB)
{
    if (!FilterableSampling || !FilterableMipAlphaHandling || level0Texture == 0 ||
        targetArrayTexture == 0)
        return false;

    const u32 minMipDimension = FilterableMipMinDimension();
    const int mipLevels =
        (NativeMipFloor || (SourceMipScaling && IsPowerOfTwo(scaleFactor))) && scaleFactor > 1
            ? NativeLimitedMipmapLevelCount(width, height, scaleFactor, minMipDimension)
            : MipmapLevelCount(width, height, minMipDimension);
    if (mipLevels <= 1)
        return true;
    if (!AlphaAwareMipShader.Ensure("3DAlphaAwareMipShader", k3DAlphaAwareMipFS))
        return false;

    if (mipLevels - 1 > static_cast<int>(Work.Mips.size())) return false;
    GLuint sourceTex = level0Texture;
    u32 sourceWidth = width;
    u32 sourceHeight = height;
    for (int level = 1; level < mipLevels; level++)
    {
        const u32 targetWidth = std::max<u32>(1, sourceWidth >> 1);
        const u32 targetHeight = std::max<u32>(1, sourceHeight >> 1);
        GLuint& targetScratch = Work.Mips[level - 1];
        if (!EnsureScratch(targetScratch, GL_RGBA8, targetWidth, targetHeight)) return false;
        RenderAlphaAwareMipLevel(sourceTex, targetScratch,
                                 static_cast<int>(sourceWidth), static_cast<int>(sourceHeight),
                                 static_cast<int>(targetWidth), static_cast<int>(targetHeight));
        RenderArtCNNRepackToArrayLayer(targetScratch, targetArrayTexture, targetLayer, static_cast<u32>(level),
                                       static_cast<int>(targetWidth), static_cast<int>(targetHeight),
                                       outputFmt, repackPolicy, true, false, preserveTransparentRGB);

        sourceTex = targetScratch;
        sourceWidth = targetWidth;
        sourceHeight = targetHeight;
    }

    return true;
}

bool TexcacheOpenGLLoader::ReadTextureArrayLayerPreviewRGBA8(GLuint sourceArrayTexture, u32 layer, u32 width, u32 height,
                                                             int outputFmt, std::vector<u32>& outputRGBA)
{
    if (sourceArrayTexture == 0 || ArtCNNOutputFB == 0)
        return false;

    GLint prevReadFramebuffer = 0;
    GLint prevReadBuffer = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFramebuffer);
    glGetIntegerv(GL_READ_BUFFER, &prevReadBuffer);

    std::vector<u32> packedData(static_cast<size_t>(width) * static_cast<size_t>(height));
    outputRGBA.resize(static_cast<size_t>(width) * static_cast<size_t>(height));

    glBindFramebuffer(GL_READ_FRAMEBUFFER, ArtCNNOutputFB);
    glFramebufferTextureLayer(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, sourceArrayTexture, 0, (GLint)layer);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0, 0, width, height,
                 FilterableSampling ? GL_RGBA : GL_RGBA_INTEGER,
                 GL_UNSIGNED_BYTE, packedData.data());

    glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFramebuffer);
    glReadBuffer(prevReadBuffer);

    switch (outputFmt)
    {
    case outputFmt_RGB6A5:
        ConvertOutputBufferToPreviewRGBA8<outputFmt_RGB6A5>(width, height, packedData.data(), outputRGBA.data());
        break;
    case outputFmt_RGBA8:
        ConvertOutputBufferToPreviewRGBA8<outputFmt_RGBA8>(width, height, packedData.data(), outputRGBA.data());
        break;
    case outputFmt_BGRA8:
        ConvertOutputBufferToPreviewRGBA8<outputFmt_BGRA8>(width, height, packedData.data(), outputRGBA.data());
        break;
    default:
        return false;
    }

    return true;
}

bool TexcacheOpenGLLoader::ReadTextureLayerPreviewRGBA8(GLuint sourceArrayTexture, u32 layer, u32 width, u32 height,
                                                        int outputFmt, std::vector<u32>& outputRGBA)
{
    if (!EnsureArtCNNBuffers())
        return false;

    return ReadTextureArrayLayerPreviewRGBA8(sourceArrayTexture, layer, width, height, outputFmt, outputRGBA);
}

bool TexcacheOpenGLLoader::ProcessTextureGPUScaleToCacheLayer(u32 width, u32 height, u32 scaleFactor, const u32* sourceRGBA,
                                                              int outputFmt, RGB6RepackPolicy repackPolicy,
                                                              bool binaryAlpha,
                                                              GLuint targetArrayTexture, u32 targetLayer,
                                                              std::vector<u32>* outputPreviewRGBA,
                                                              bool alphaAwareMipChain,
                                                              bool allowFilterableBinaryAlphaDefaultMips,
                                                              bool preserveTransparentRGB,
                                                              const TextureSamplingBounds* edgeBounds,
                                                              bool* restrictedScale)
{
    if (restrictedScale)
        *restrictedScale = false;
    if (FilterableSampling && FilterableMipAlphaHandling && binaryAlpha &&
        !alphaAwareMipChain && !allowFilterableBinaryAlphaDefaultMips)
        return false;

    GLuint outputTexture = 0;
    // Full-sheet exports and all mip/filter consumers require a complete
    // result, including margins outside the variant's drawing bounds.
    const bool fullSheet = outputPreviewRGBA || alphaAwareMipChain ||
        FilterableSampling || SourceMipScaling || outputFmt != outputFmt_RGB6A5;
    if (!ProcessTextureGPUScaleToTexture(width, height, scaleFactor, sourceRGBA, outputTexture,
                                         fullSheet ? nullptr : edgeBounds, restrictedScale))
        return false;

    GLint prevDrawFramebuffer = 0;
    GLint prevReadFramebuffer = 0;
    GLint prevProgram = 0;
    GLint prevVAO = 0;
    GLint prevArrayBuffer = 0;
    GLint prevActiveTexture = 0;
    GLint prevTex0 = 0;
    GLint prevViewport[4] = {};
    GLint prevDrawBuffer = 0;
    GLint prevReadBuffer = 0;
    GLint maxDrawBuffers = 1;
    std::vector<GLenum> prevDrawBuffers;
    GLboolean prevDepthTest = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prevStencilTest = glIsEnabled(GL_STENCIL_TEST);
    GLboolean prevBlend = glIsEnabled(GL_BLEND);
    GLboolean prevScissor = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean prevDepthMask = GL_TRUE;
    GLboolean prevColorMask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};

    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFramebuffer);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFramebuffer);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVAO);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prevArrayBuffer);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    glGetIntegerv(GL_DRAW_BUFFER, &prevDrawBuffer);
    glGetIntegerv(GL_READ_BUFFER, &prevReadBuffer);
    glGetIntegerv(GL_MAX_DRAW_BUFFERS, &maxDrawBuffers);
    maxDrawBuffers = std::max(1, maxDrawBuffers);
    prevDrawBuffers.resize((size_t)maxDrawBuffers, GL_NONE);
    for (GLint i = 0; i < maxDrawBuffers; i++)
    {
        GLint drawBuffer = GL_NONE;
        glGetIntegerv(GL_DRAW_BUFFER0 + i, &drawBuffer);
        prevDrawBuffers[(size_t)i] = (GLenum)drawBuffer;
    }
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prevDepthMask);
    glGetBooleani_v(GL_COLOR_WRITEMASK, 0, prevColorMask);

    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex0);
    glActiveTexture(prevActiveTexture);

    auto restoreState = [&]()
    {
        GLint restoreDrawFramebuffer = prevDrawFramebuffer;
        GLint restoreReadFramebuffer = prevReadFramebuffer;
        if (restoreDrawFramebuffer != 0 && !glIsFramebuffer((GLuint)restoreDrawFramebuffer))
            restoreDrawFramebuffer = 0;
        if (restoreReadFramebuffer != 0 && !glIsFramebuffer((GLuint)restoreReadFramebuffer))
            restoreReadFramebuffer = 0;

        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, restoreDrawFramebuffer);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, restoreReadFramebuffer);

        GLint restoreDrawBuffer = prevDrawBuffer;
        GLint restoreReadBuffer = prevReadBuffer;
        if (restoreDrawFramebuffer == 0 && IsColorAttachmentEnum(restoreDrawBuffer))
            restoreDrawBuffer = GL_BACK;
        if (restoreReadFramebuffer == 0 && IsColorAttachmentEnum(restoreReadBuffer))
            restoreReadBuffer = GL_BACK;

        if (restoreDrawFramebuffer == 0)
            glDrawBuffer(restoreDrawBuffer);
        else if (!prevDrawBuffers.empty())
            glDrawBuffers((GLsizei)prevDrawBuffers.size(), prevDrawBuffers.data());
        else
            glDrawBuffer(restoreDrawBuffer);
        glReadBuffer(restoreReadBuffer);
        glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
        if (prevDepthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
        if (prevStencilTest) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
        if (prevBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
        if (prevScissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
        glDepthMask(prevDepthMask);
        glColorMaski(0, prevColorMask[0], prevColorMask[1], prevColorMask[2], prevColorMask[3]);
        glUseProgram((prevProgram != 0 && glIsProgram((GLuint)prevProgram)) ? prevProgram : 0);
        glBindVertexArray((prevVAO != 0 && glIsVertexArray((GLuint)prevVAO)) ? prevVAO : 0);
        glBindBuffer(GL_ARRAY_BUFFER, (prevArrayBuffer != 0 && glIsBuffer((GLuint)prevArrayBuffer)) ? prevArrayBuffer : 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, (prevTex0 != 0 && glIsTexture((GLuint)prevTex0)) ? prevTex0 : 0);
        glActiveTexture(prevActiveTexture);
    };

    if (!EnsureRepackProgram())
    {
        restoreState();
        return false;
    }

    if (alphaAwareMipChain &&
        !RenderGPUAlphaAwareMipChain(outputTexture, targetArrayTexture, targetLayer,
                                     width * scaleFactor, height * scaleFactor, scaleFactor, outputFmt, repackPolicy,
                                     preserveTransparentRGB))
    {
        restoreState();
        return false;
    }

    RenderArtCNNRepackToArrayLayer(outputTexture, targetArrayTexture, targetLayer, 0,
                                   width * scaleFactor, height * scaleFactor, outputFmt, repackPolicy,
                                   binaryAlpha,
                                   !alphaAwareMipChain, preserveTransparentRGB);

    if (outputPreviewRGBA != nullptr)
    {
        if (!ReadTextureArrayLayerPreviewRGBA8(targetArrayTexture, targetLayer,
                width * scaleFactor, height * scaleFactor,
                outputFmt, *outputPreviewRGBA))
            outputPreviewRGBA->clear();
    }

    restoreState();
    return true;
}

bool TexcacheOpenGLLoader::ProcessTextureGPUScale(u32 width, u32 height, u32 scaleFactor, const u32* sourceRGBA, std::vector<u32>& outputRGBA)
{
    GLuint outputTexture = 0;
    if (!ProcessTextureGPUScaleToTexture(width, height, scaleFactor, sourceRGBA, outputTexture))
        return false;

    return ReadScaledTextureRGBA8(outputTexture, width * scaleFactor, height * scaleFactor, outputRGBA);
}

}
