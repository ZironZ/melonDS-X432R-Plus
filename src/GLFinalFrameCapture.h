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

#ifndef GL_FINAL_FRAME_CAPTURE_H
#define GL_FINAL_FRAME_CAPTURE_H

#include <string>
#include <vector>
#include "OpenGLSupport.h"
#include "RendererDebug.h"

namespace melonDS
{

// Owns rolling diagnostic snapshots of the two presented screens.
class GLFinalFrameCapture
{
public:
    GLFinalFrameCapture() = default;
    ~GLFinalFrameCapture();
    GLFinalFrameCapture(const GLFinalFrameCapture&) = delete;
    GLFinalFrameCapture& operator=(const GLFinalFrameCapture&) = delete;

    void Init();
    void Reset();
    bool IsEnabled() const { return Enabled; }
    bool Resize(int frameWidth, int frameHeight);
    bool SetEnabled(bool enabled, int frameCount, int frameWidth, int frameHeight,
                    int screenHeight, std::string* status);
    void Capture(GLuint framebuffer, WholeScene2DFinalDebugFrame frame);
    bool Read(std::vector<WholeScene2DFinalDebugFrame>& frames, std::string* status) const;

private:
    struct Slot
    {
        bool Valid = false;
        u64 Serial = 0;
        WholeScene2DFinalDebugFrame Metadata;
    };

    void ReleaseStorage();

    bool Enabled = false;
    int Capacity = 0;
    int WriteIndex = 0;
    u64 NextSerial = 0;
    GLuint Texture {};
    GLuint Framebuffer {};
    int Width = 0;
    int Height = 0;
    std::vector<Slot> Slots;
};

}

#endif
