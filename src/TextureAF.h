// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "RendererSettings.h"
#include "Platform.h"
#include <array>
#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace melonDS::TextureAF
{
using Filter = RendererSettings::TextureFilterSettings;
using Mode = Filter::AFMode;
enum class Result { Inconclusive, Passed, WrongGradient, WrongLayer };

inline bool Failed(Result r)
{
    return r == Result::WrongGradient || r == Result::WrongLayer;
}

// Zero taps uses the driver. Unsupported driver AF retains the existing
// trilinear path. Only a positive correctness failure selects manual in Auto.
template<class Probe>
int Select(const Filter& filter, float limit, const std::string& key, Probe probe)
{
    if (filter.Anisotropy <= 1) return 0;
    if (filter.Implementation == Mode::Manual) return filter.Anisotropy;
    if (filter.Implementation == Mode::Hardware || limit <= 1) return 0;
    static std::mutex mutex;
    static std::unordered_map<std::string, Result> results;
    const std::string id = key + "/" + std::to_string(filter.Anisotropy);
    std::lock_guard<std::mutex> lock(mutex);
    auto found = results.find(id);
    if (found == results.end())
    {
        const auto result = probe();
        found = results.emplace(id, result).first;
        const char* reason = result == Result::WrongLayer ? "wrong array layer" :
            result == Result::WrongGradient ? "lookup depends on neighboring invocations" :
            result == Result::Passed ? "controls passed" : "inconclusive";
        Platform::Log(Platform::LogLevel::Info, "Automatic AF %s: %s, using %s\n",
                      id.c_str(), reason, Failed(result) ? "manual" : "driver");
    }
    return Failed(found->second) ? filter.Anisotropy : 0;
}

// Shared by fragment and compute shaders. Work in texels, including for
// rectangular arrays. Use the principal axis of the footprint, not the longer
// column of the Jacobian. Clamp individual taps to any active sprite inset.
inline std::string ManualShader(int taps)
{
    if (!taps) return {};
    return "\n#define MANUAL_AF_TAPS " + std::to_string(taps) + R"(
vec4 ManualSample(sampler2DArray tex, vec3 coord, vec2 dx, vec2 dy, vec2 size,
                  vec2 lower, vec2 upper)
{
    vec2 x = dx * size, y = dy * size;
    float a = dot(x,x), b = dot(y,y), c = dot(x,y);
    float theta = (c == 0.0 && a == b) ? 0.0 : 0.5 * atan(2.0*c, a-b);
    vec2 rot = vec2(cos(theta), sin(theta));
    vec2 axis = dx*rot.x + dy*rot.y;
    float major = length(axis*size);
    float minor = max(1.0, max(major/float(MANUAL_AF_TAPS), length(y*rot.x-x*rot.y)));
    // Subtracting normalized UVs can leave a few ulps of excess length.
    // Near an integral footprint this used to turn one center sample into
    // two off-center taps. Allow 1/4096 texel of error only at the tap
    // decision, preserving the original axis, coordinates and mip LOD.
    float taps = ceil((major - 1.0/4096.0) / minor);
    int count = int(clamp(taps, 1.0, float(MANUAL_AF_TAPS)));
    float lod = log2(minor);
    vec4 color = vec4(0.0);
    for (int i=0; i<MANUAL_AF_TAPS; ++i)
    {
        if (i>=count) break;
        vec2 uv = coord.xy + axis*((float(i)+0.5)/float(count)-0.5);
        if (upper.x > lower.x && upper.y > lower.y) uv = clamp(uv, lower, upper);
        color += textureLod(tex, vec3(uv,coord.z), lod);
    }
    return color/float(count);
}
)";
}

constexpr int Size = 64, Levels = 7, Width = 64, Height = 16;
using Pixel = std::array<unsigned char,4>;
using Output = std::array<Pixel,Width*Height>;

inline std::vector<Pixel> Mip(int level)
{
    int size = Size >> level;
    std::vector<Pixel> pixels(2*size*size);
    for (int i=0; i<int(pixels.size()); ++i)
        pixels[i] = {static_cast<unsigned char>(level*32),
                     static_cast<unsigned char>(level ? 128 : ((i/size)&1)*255),
                     static_cast<unsigned char>(i<size*size ? 32 : 224), 255};
    return pixels;
}

// First four groups are pairs with identical isotropic gradients but vastly
// different spacing between neighboring invocations. The next two exercise a
// discontinuity and a rotated footprint. Directional tests are quality only.
inline constexpr const char* Samples = R"(
vec4 sampleAF(ivec2 pos)
{
    int groupID = pos.x / 8;
    vec2 p = vec2(pos & ivec2(7));
    vec2 uv = (vec2(2.5) + p * ((groupID & 1)==0 ? 1.0 : 8.0))/64.0;
    if (groupID == 4) uv += mod(p,2.0)*0.5;
    vec2 dx = vec2(1,0), dy = vec2(0,1);
    if (groupID == 2 || groupID == 3) { dx *= 8.0; dy *= 8.0; }
    if (groupID == 5) { dx = vec2(0,1); dy = vec2(-1,0); }
    if (groupID == 6) dx *= 8.0;
    if (groupID == 7) { dx = vec2(6,6); dy = vec2(-0.7,0.7); }
    return textureGrad(probeTex, vec3(uv, float(pos.y/8)), dx/64.0, dy/64.0);
}
)";

inline std::string ComputeSource(bool vk)
{
    return std::string(vk ? "#version 450\n" : "#version 430\n") + R"(
layout(local_size_x=8,local_size_y=8) in;
layout(binding=0) uniform sampler2DArray probeTex;
layout(std430,binding=1) buffer Readout { uint rgba[]; };
)" + Samples + R"(
void main()
{
    ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
    rgba[pos.y*64+pos.x] = packUnorm4x8(sampleAF(pos));
}
)";
}

inline Result Evaluate(const Output& out)
{
    // Require both reference levels in both layers. Failed setup, missing
    // readback and uniformly blurry output cannot prove a driver bug.
    int wrongLayer=0, wrongGradient=0, anchors=0;
    for (int y=0; y<Height; ++y)
    for (int x=0; x<8; ++x)
    {
        const auto pixel = [&](int group) { return out[y*Width+group*8+x]; };
        for (int g=0; g<8; ++g)
        {
            auto p=pixel(g);
            if (p[3]!=255 || (p[2]!=32 && p[2]!=224)) return Result::Inconclusive;
            if (p[2]!=(y<8 ? 32 : 224)) ++wrongLayer;
        }
        if (pixel(0)[0]>16 || std::abs(int(pixel(3)[0])-96)>16) continue;
        ++anchors;
        if (pixel(1)[0]>=80 && pixel(2)[0]<=16 && pixel(4)[0]>=80 && pixel(5)[0]>=80)
            ++wrongGradient;
    }
    if (anchors<120) return Result::Inconclusive;
    if (wrongLayer>=64) return Result::WrongLayer;
    if (wrongGradient>=120) return Result::WrongGradient;
    return Result::Passed;
}
}
