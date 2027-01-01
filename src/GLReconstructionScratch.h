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

#ifndef GL_RECONSTRUCTION_SCRATCH_H
#define GL_RECONSTRUCTION_SCRATCH_H

#include "OpenGLSupport.h"
#include "types.h"

namespace melonDS
{

class GLRenderer;

// Exact-size scratch textures for one 2D engine. Contents are transient and
// only the allocation survives engine reset or a change in output scale.
class GLReconstructionScratch
{
public:
    explicit GLReconstructionScratch(GLRenderer& parent) : Parent(parent) {}
    ~GLReconstructionScratch();
    GLReconstructionScratch(const GLReconstructionScratch&) = delete;
    GLReconstructionScratch& operator=(const GLReconstructionScratch&) = delete;

    bool EnsureWorkTexture(int index, int width, int height);
    bool EnsureResultTexture(int width, int height);
    bool EnsureAlphaTextures(int width, int height, int scale);
    GLuint WorkTexture(int index) const { return CuNNyWorkTex[index]; }
    GLuint ResultTexture() const { return StrictAffineCuNNy2xTex; }
    GLuint AlphaTexture(int index) const { return ReconstructionAlphaWorkTex[index]; }

private:
    friend struct GLRendererLifetimeTestAccess;
    GLRenderer& Parent;

    struct ReconstructionScratch
    {
        GLuint Texture = 0;
        u32 Width = 0, Height = 0;
        u64 LastUse = 0;
        u64 Bytes() const { return u64(Width) * Height * 8; } // RGBA16F
    };
    // Each ping-pong index owns its own LRU: replacing an output can never
    // evict the other index, which may still be the input of the next pass.
    static constexpr u64 ReconstructionScratchBudget = 16 * 1024 * 1024;
    static constexpr int ReconstructionScratchEntries = 4;
    struct ReconstructionScratchSet
    {
        ReconstructionScratch Entries[ReconstructionScratchEntries] {};
        ReconstructionScratch Large {};
        u64 Clock = 0;
    };
    // Result and alpha roles cannot evict one another's live inputs. Each
    // retains at most 8 MiB / four exact sizes, or one oversized working
    // allocation. This bounds retention, not the largest supported image.
    static constexpr u64 ReconstructionResultBudget = 8 * 1024 * 1024;
    ReconstructionScratchSet CuNNyResultScratch, AlphaScratch[3];
    ReconstructionScratch CuNNyScratch[2][ReconstructionScratchEntries] {};
    // Requests exceeding the retained-storage budget keep the old renderer's
    // one working allocation per index. These are released on returning to
    // ordinary sizes; large backgrounds remain supported without an unbounded
    // collection of oversized textures.
    ReconstructionScratch CuNNyLargeScratch[2] {};
    u64 CuNNyScratchClock = 0;
    GLuint CuNNyWorkTex[2] {}; // Borrowed selections, never deleted directly.
    GLuint StrictAffineCuNNy2xTex = 0; // Borrowed from CuNNyResultScratch.
    GLuint ReconstructionAlphaWorkTex[3] {}; // Borrowed from AlphaScratch.

    bool EnsureReconstructionScratch(
        ReconstructionScratch (&entries)[ReconstructionScratchEntries], ReconstructionScratch& large,
        u64& clock, GLuint& selected, int width, int height, u64 budget);
};

}

#endif
