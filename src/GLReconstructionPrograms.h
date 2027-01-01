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

#ifndef GL_RECONSTRUCTION_PROGRAMS_H
#define GL_RECONSTRUCTION_PROGRAMS_H

#include "GLUniformLocations.h"
#include "LocalizedArtworkCoverage.h"
#include "RendererSettings.h"
#include <array>

namespace melonDS
{

// One lazy program set for both 2D engines of a GL renderer. Each engine
// keeps its own working textures and binds the shared programs for its passes.
class GLReconstructionPrograms
{
public:
    explicit GLReconstructionPrograms(bool cnnHalf = false, bool cuNNyVectors = false)
        : RequestCNNHalf(cnnHalf), CuNNyVectors(cuNNyVectors) {}
    ~GLReconstructionPrograms();
    GLReconstructionPrograms(const GLReconstructionPrograms&) = delete;
    GLReconstructionPrograms& operator=(const GLReconstructionPrograms&) = delete;

    bool EnsureSpline36Programs();
    bool EnsureArtCNNComputePrograms(int model = -1);
    bool EnsureNNEDI3ComputePrograms();
    bool EnsureCuNNyPrograms();
    GLuint GetLocalizedAffinePatch();
    void BindSpriteCoverage(const LocalizedArtworkCoverage& coverage,LocalizedArtworkCoverage::Padding padding);

    GLuint Spline36Row() const { return Spline36RowShader; }
    GLuint Spline36Column() const { return Spline36ColumnShader; }
    GLuint ArtCNNConv(int model, int pass) const { return ArtCNNConvShaders[model][pass]; }
    GLuint ArtCNNDepthToSpace(int model) const { return ArtCNNDepthToSpaceShaders[model]; }
    GLuint NNEDI3Vertical() const { return NNEDI3VerticalComputeShader; }
    GLuint NNEDI3Horizontal() const { return NNEDI3HorizontalComputeShader; }
    GLuint CuNNyInput(int model) const { return CuNNyInShaders[model]; }
    GLuint CuNNyConv(int model, int pass) const { return CuNNyConvShaders[model][pass]; }
    GLuint CuNNyOutput(int model) const { return CuNNyOutShaders[model]; }

private:
    const bool RequestCNNHalf;
    const bool CuNNyVectors;
    GLuint LocalizedAffinePatchShader {};
    GLuint SpriteCoverageTexture {};
    std::vector<u32> SpriteCoverageCells;
    bool LocalizedAffinePatchAttempted = false;
    GLuint Spline36RowShader {};
    GLuint Spline36ColumnShader {};
    bool Spline36PassesAttempted {};
    GLuint ArtCNNConvShaders[RendererSettings::GLArtCNNModelCount][7] {};
    GLuint ArtCNNDepthToSpaceShaders[RendererSettings::GLArtCNNModelCount] {};
    GLuint NNEDI3VerticalComputeShader {};
    GLuint NNEDI3HorizontalComputeShader {};
    GLuint CuNNyInShaders[RendererSettings::GLCuNNyModelCount] {};
    GLuint CuNNyConvShaders[RendererSettings::GLCuNNyModelCount][RendererSettings::GLCuNNyMaxConvPasses] {};
    GLuint CuNNyOutShaders[RendererSettings::GLCuNNyModelCount] {};
    bool CuNNyProgramsReady = false;
    bool CuNNyProgramsFailed = false;
    std::array<bool, RendererSettings::GLArtCNNModelCount> ArtCNNComputeProgramsReady {};
    std::array<bool, RendererSettings::GLArtCNNModelCount> ArtCNNComputeProgramsFailed {};
    bool NNEDI3ComputeProgramsReady = false;
    bool NNEDI3ComputeProgramsFailed = false;
};

inline void SetArtCNNComputeSizeUniforms(OpenGL::UniformLocations& uniforms, GLuint shader,
                                         int nativeWidth, int nativeHeight)
{
    auto setSize = [&](const char* size, const char* point, GLfloat w, GLfloat h)
    {
        uniforms.Set2f(shader, size, w, h);
        uniforms.Set2f(shader, point, 1.0f / w, 1.0f / h);
    };
    const GLfloat width = (GLfloat)nativeWidth;
    const GLfloat height = (GLfloat)nativeHeight;
    const GLfloat width2x = width * 2.0f;
    const GLfloat height2x = height * 2.0f;

    setSize("LUMA_size", "LUMA_pt", width, height);
    setSize("conv2d_size", "conv2d_pt", width2x, height2x);
    setSize("conv2d_1_size", "conv2d_1_pt", width2x, height2x);
    setSize("conv2d_2_size", "conv2d_2_pt", width2x, height2x);
    setSize("conv2d_3_size", "conv2d_3_pt", width2x, height2x);
    setSize("conv2d_4_size", "conv2d_4_pt", width2x, height2x);
    setSize("conv2d_5_size", "conv2d_5_pt", width2x, height2x);
    setSize("conv2d_6_size", "conv2d_6_pt", width, height);
}

}

#endif
