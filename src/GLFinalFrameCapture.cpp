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

#include <algorithm>
#include <utility>
#include "GLFinalFrameCapture.h"

namespace melonDS
{

GLFinalFrameCapture::~GLFinalFrameCapture()
{
    ReleaseStorage();
}

void GLFinalFrameCapture::Init()
{
    glGenTextures(1, &Texture);
    glGenFramebuffers(1, &Framebuffer);
}

void GLFinalFrameCapture::ReleaseStorage()
{
    if (Texture)
    {
        glDeleteTextures(1, &Texture);
        Texture = 0;
    }
    if (Framebuffer)
    {
        glDeleteFramebuffers(1, &Framebuffer);
        Framebuffer = 0;
    }
}


bool GLFinalFrameCapture::Resize(int frameWidth, int frameHeight)
{
    if (!Enabled || Capacity <= 0)
        return false;

    if (Texture == 0)
        glGenTextures(1, &Texture);
    if (Framebuffer == 0)
        glGenFramebuffers(1, &Framebuffer);

    if (Width == frameWidth &&
        Height == frameHeight &&
        static_cast<int>(Slots.size()) == Capacity)
    {
        return true;
    }

    GLint prevActiveTexture = GL_TEXTURE0;
    GLint prevArrayBinding = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTexture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &prevArrayBinding);

    glBindTexture(GL_TEXTURE_2D_ARRAY, Texture);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage3D(GL_TEXTURE_2D_ARRAY,
                 0,
                 GL_RGBA,
                 frameWidth,
                 frameHeight,
                 Capacity * 2,
                 0,
                 GL_RGBA,
                 GL_UNSIGNED_BYTE,
                 nullptr);
    glBindTexture(GL_TEXTURE_2D_ARRAY, prevArrayBinding);
    glActiveTexture(prevActiveTexture);

    Width = frameWidth;
    Height = frameHeight;
    WriteIndex = 0;
    Slots.assign(Capacity, {});
    return true;
}

void GLFinalFrameCapture::Reset()
{
    WriteIndex = 0;
    Slots.assign(Capacity > 0 ? Capacity : 0, {});
}

void GLFinalFrameCapture::Capture(GLuint framebuffer, WholeScene2DFinalDebugFrame frame)
{
    GLint prevReadFB = 0;
    GLint prevDrawFB = 0;
    GLint prevReadBuffer = GL_COLOR_ATTACHMENT0;
    GLint prevDrawBuffers[2] = {GL_COLOR_ATTACHMENT0, GL_NONE};
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFB);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFB);
    glGetIntegerv(GL_READ_BUFFER, &prevReadBuffer);
    glGetIntegerv(GL_DRAW_BUFFER0, &prevDrawBuffers[0]);
    glGetIntegerv(GL_DRAW_BUFFER1, &prevDrawBuffers[1]);

    const int slot = WriteIndex;
    const int topLayer = slot * 2;
    const int bottomLayer = topLayer + 1;

    const int frameWidth = Width;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, Framebuffer);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);

    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, Texture, 0, topLayer);
    glBlitFramebuffer(0, 0, frameWidth, Height,
                      0, 0, frameWidth, Height,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);

    glReadBuffer(GL_COLOR_ATTACHMENT1);
    glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, Texture, 0, bottomLayer);
    glBlitFramebuffer(0, 0, frameWidth, Height,
                      0, 0, frameWidth, Height,
                      GL_COLOR_BUFFER_BIT, GL_NEAREST);

    const u64 serial = NextSerial++;
    Slots[slot].Valid = true;
    Slots[slot].Serial = serial;
    frame.Serial = serial;
    Slots[slot].Metadata = std::move(frame);
    WriteIndex = (WriteIndex + 1) % Capacity;

    glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFB);
    glReadBuffer(prevReadBuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFB);
    if (prevDrawFB != 0 && prevDrawBuffers[1] != GL_NONE)
    {
        const GLenum drawBuffers[2] = {
            static_cast<GLenum>(prevDrawBuffers[0]),
            static_cast<GLenum>(prevDrawBuffers[1]),
        };
        glDrawBuffers(2, drawBuffers);
    }
    else
    {
        glDrawBuffer(prevDrawBuffers[0]);
    }
}

bool GLFinalFrameCapture::SetEnabled(bool enabled, int frameCount, int frameWidth, int frameHeight,
                                    int screenHeight, std::string* status)
{
    if (frameCount <= 0)
        frameCount = 60;
    if (frameCount > 180)
        frameCount = 180;

    Enabled = enabled;
    Capacity = enabled ? frameCount : 0;
    WriteIndex = 0;
    NextSerial = 0;
    Width = 0;
    Height = 0;
    Slots.clear();

    if (!enabled)
        ReleaseStorage();

    if (enabled && !Resize(frameWidth, frameHeight))
    {
        Enabled = false;
        Capacity = 0;
        if (status)
            *status = "Failed to allocate whole-scene rolling debug capture.";
        return false;
    }

    if (status)
    {
        if (enabled)
        {
            const u64 bytes =
                static_cast<u64>(Width) *
                static_cast<u64>(screenHeight) *
                2u *
                static_cast<u64>(Capacity) *
                4u;
            *status = "Whole-scene rolling debug capture enabled: ";
            *status += std::to_string(Capacity);
            *status += " frames, ";
            *status += std::to_string(bytes / (1024u * 1024u));
            *status += " MiB GPU texture ring.";
        }
        else
        {
            *status = "Whole-scene rolling debug capture disabled.";
        }
    }

    return true;
}

bool GLFinalFrameCapture::Read(std::vector<WholeScene2DFinalDebugFrame>& frames,
                               std::string* status) const
{
    frames.clear();

    if (!Enabled ||
        Capacity <= 0 ||
        Width <= 0 ||
        Height <= 0)
    {
        if (status)
            *status = "Whole-scene rolling debug capture is not active.";
        return false;
    }

    std::vector<int> slotOrder;
    for (int i = 0; i < static_cast<int>(Slots.size()); i++)
    {
        if (Slots[i].Valid)
            slotOrder.push_back(i);
    }

    std::sort(slotOrder.begin(), slotOrder.end(), [this](int a, int b) {
        return Slots[a].Serial < Slots[b].Serial;
    });

    GLint prevPackAlignment = 4;
    glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, Framebuffer);
    glReadBuffer(GL_COLOR_ATTACHMENT0);

    const size_t pixelCount = static_cast<size_t>(Width) *
                              static_cast<size_t>(Height);
    for (int slot : slotOrder)
    {
        WholeScene2DFinalDebugFrame frame = Slots[slot].Metadata;
        frame.Width = Width;
        frame.Height = Height;
        frame.TopRGBA.resize(pixelCount);
        frame.BottomRGBA.resize(pixelCount);

        glFramebufferTextureLayer(GL_READ_FRAMEBUFFER,
                                  GL_COLOR_ATTACHMENT0,
                                  Texture,
                                  0,
                                  slot * 2);
        glReadPixels(0,
                     0,
                     Width,
                     Height,
                     GL_RGBA,
                     GL_UNSIGNED_BYTE,
                     frame.TopRGBA.data());

        glFramebufferTextureLayer(GL_READ_FRAMEBUFFER,
                                  GL_COLOR_ATTACHMENT0,
                                  Texture,
                                  0,
                                  slot * 2 + 1);
        glReadPixels(0,
                     0,
                     Width,
                     Height,
                     GL_RGBA,
                     GL_UNSIGNED_BYTE,
                     frame.BottomRGBA.data());

        frames.push_back(std::move(frame));
    }

    glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

    if (status)
    {
        *status = "Read ";
        *status += std::to_string(frames.size());
        *status += " rolling final frames.";
    }

    return !frames.empty();
}

}
