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

#include "OpenGLSupport.h"
#include "RendererSettings.h"

namespace melonDS
{

// One lazy program set for both 2D engines of a GL renderer. Each engine
// keeps its own working textures and binds the shared programs for its passes.
class GLReconstructionPrograms
{
public:
    GLReconstructionPrograms() = default;
    ~GLReconstructionPrograms();
    GLReconstructionPrograms(const GLReconstructionPrograms&) = delete;
    GLReconstructionPrograms& operator=(const GLReconstructionPrograms&) = delete;

    bool EnsureSpline36Programs();
    bool EnsureArtCNNComputePrograms();
    bool EnsureNNEDI3ComputePrograms();
    bool EnsureCuNNyPrograms();
    GLuint GetLocalizedAffinePatch();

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
    GLuint LocalizedAffinePatchShader {};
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
    bool ArtCNNComputeProgramsReady = false;
    bool ArtCNNComputeProgramsFailed = false;
    bool NNEDI3ComputeProgramsReady = false;
    bool NNEDI3ComputeProgramsFailed = false;
};

}

#endif
