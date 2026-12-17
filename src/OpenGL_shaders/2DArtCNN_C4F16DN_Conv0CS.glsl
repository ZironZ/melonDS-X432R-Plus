/*
    ArtCNN - https://github.com/Artoriuz/ArtCNN
    Model weights Copyright (c) 2024 João Chrisóstomo

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.

    GLSL compute port Copyright 2026 ZironZ. The port is part of melonDS and is
    distributed under GPL-3.0-or-later.
*/

#version 430 core
#ifndef VULKAN_ARTCNN
#define ARTCNN_BIAS_LAST false
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : enable
#ifdef GL_EXT_shader_explicit_arithmetic_types_float16
#   define V4 f16vec4
#   define M4 f16mat4
#   define F float16_t
#else
#   define V4 vec4
#   define M4 mat4
#   define F float
#endif

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, binding = 0) writeonly uniform image2D out_image;

uniform sampler2D LUMA_raw;
uniform sampler2D conv2d_raw;
uniform sampler2D conv2d_1_raw;
uniform sampler2D conv2d_2_raw;
uniform sampler2D conv2d_3_raw;
uniform sampler2D conv2d_4_raw;
uniform sampler2D conv2d_5_raw;
uniform sampler2D conv2d_6_raw;

uniform float LUMA_mul;
uniform float conv2d_mul;
uniform float conv2d_1_mul;
uniform float conv2d_2_mul;
uniform float conv2d_3_mul;
uniform float conv2d_4_mul;
uniform float conv2d_5_mul;
uniform float conv2d_6_mul;

uniform vec2 LUMA_size;
uniform vec2 conv2d_size;
uniform vec2 conv2d_1_size;
uniform vec2 conv2d_2_size;
uniform vec2 conv2d_3_size;
uniform vec2 conv2d_4_size;
uniform vec2 conv2d_5_size;
uniform vec2 conv2d_6_size;
uniform vec2 LUMA_pt;
uniform vec2 conv2d_pt;
uniform vec2 conv2d_1_pt;
uniform vec2 conv2d_2_pt;
uniform vec2 conv2d_3_pt;
uniform vec2 conv2d_4_pt;
uniform vec2 conv2d_5_pt;
uniform vec2 conv2d_6_pt;

vec4 artcnn_texel_fetch(sampler2D tex, ivec2 pos)
{
    ivec2 size = textureSize(tex, 0);
    if (any(lessThan(pos, ivec2(0))) || any(greaterThanEqual(pos, size)))
        return vec4(0.0);
    return texelFetch(tex, pos, 0);
}

#endif // VULKAN_ARTCNN

//!DESC ArtCNN C4F16 DN (Conv2D)
//!COMPUTE 24 32 12 16
//!HOOK LUMA
//!BIND LUMA
//!SAVE conv2d
//!WIDTH LUMA.w 2.0 *
//!HEIGHT LUMA.h 2.0 *
//!COMPONENTS 4
//!WHEN OUTPUT.w LUMA.w / 1.3 > OUTPUT.h LUMA.h / 1.3 > *
const ivec2 ksize = ivec2(3, 3);
const ivec2 offset = ksize / 2;
const ivec2 wg_size = ivec2(8, 8);
const ivec2 isize = ivec2(10, 10);
shared F inp[1][10][10];
void main() {
    const uvec2 local_xy = gl_LocalInvocationID.xy;
    ivec2 base = ivec2(gl_WorkGroupID) * wg_size;
    for (uint y = local_xy.y; y < isize.y; y += wg_size.y) {
        for (uint x = local_xy.x; x < isize.x; x += wg_size.x) {
            const ivec2 input_base = (base + ivec2(x,y) - offset) * ivec2(1, 1);
            inp[0][y][x] = F(LUMA_mul * artcnn_texel_fetch(LUMA_raw, input_base + ivec2(0, 0)).x);
        }
    }

    barrier();
    if (gl_GlobalInvocationID.x >= uint(LUMA_size.x) || gl_GlobalInvocationID.y >= uint(LUMA_size.y))
        return;
    const V4 bias0 = V4(0.005000432, -0.010236794, -0.014935676, -0.046207584);
    V4 result0 = ARTCNN_BIAS_LAST ? V4(0.0) : bias0;
    const V4 bias1 = V4(-0.028179219, -0.004517557, 0.00014788302, 0.0035856056);
    V4 result1 = ARTCNN_BIAS_LAST ? V4(0.0) : bias1;
    const V4 bias2 = V4(0.032914076, 0.00020142968, -0.0065285224, -0.0065012206);
    V4 result2 = ARTCNN_BIAS_LAST ? V4(0.0) : bias2;
    const V4 bias3 = V4(0.002272252, 0.010490689, 0.014113876, -0.06348713);
    V4 result3 = ARTCNN_BIAS_LAST ? V4(0.0) : bias3;
    const F inp_0_0_0 = inp[0][local_xy.y + 0][local_xy.x + 0];
    const F inp_0_1_0 = inp[0][local_xy.y + 0][local_xy.x + 1];
    const F inp_0_2_0 = inp[0][local_xy.y + 0][local_xy.x + 2];
    const F inp_0_0_1 = inp[0][local_xy.y + 1][local_xy.x + 0];
    const F inp_0_1_1 = inp[0][local_xy.y + 1][local_xy.x + 1];
    const F inp_0_2_1 = inp[0][local_xy.y + 1][local_xy.x + 2];
    const F inp_0_0_2 = inp[0][local_xy.y + 2][local_xy.x + 0];
    const F inp_0_1_2 = inp[0][local_xy.y + 2][local_xy.x + 1];
    const F inp_0_2_2 = inp[0][local_xy.y + 2][local_xy.x + 2];
    result0 += V4(-0.031936917, -0.12498426, 0.019247064, 0.043321293) * inp_0_0_0;
    result0 += V4(0.0324228, 0.15786779, 0.093572296, 0.12223211) * inp_0_1_0;
    result0 += V4(-0.008010341, 0.11386231, -0.07220623, 0.062144116) * inp_0_2_0;
    result0 += V4(-0.017256076, 0.051489502, -0.021640493, 0.16445197) * inp_0_0_1;
    result0 += V4(-0.05208898, -0.06893944, -0.34209797, 0.26306182) * inp_0_1_1;
    result0 += V4(-0.22330455, -0.13612887, 0.070612304, 0.11175349) * inp_0_2_1;
    result0 += V4(0.032759942, 0.1523859, 0.009016861, 0.094373636) * inp_0_0_2;
    result0 += V4(0.10492912, -0.10173742, 0.19048259, -0.00072423404) * inp_0_1_2;
    result0 += V4(0.16503376, -0.017707495, 0.051095057, 0.0885737) * inp_0_2_2;
    result1 += V4(0.075178064, -0.053005736, -0.1116903, 0.01338327) * inp_0_0_0;
    result1 += V4(-0.05177772, -0.03640289, 0.010358838, -0.18368039) * inp_0_1_0;
    result1 += V4(0.02753785, 0.112010606, 0.042722113, 0.117747955) * inp_0_2_0;
    result1 += V4(-0.04285177, 0.076704614, 0.11607434, -0.0305754) * inp_0_0_1;
    result1 += V4(0.099548064, -0.15293168, 0.12925005, 0.1437974) * inp_0_1_1;
    result1 += V4(-0.116974674, 0.23881362, -0.1826676, -0.091472775) * inp_0_2_1;
    result1 += V4(0.043361172, -0.013535253, 0.0058491337, 0.02681981) * inp_0_0_2;
    result1 += V4(0.08957939, -0.22580828, -0.08981081, 0.043160103) * inp_0_1_2;
    result1 += V4(-0.07271555, 0.051607724, 0.08303654, -0.040631983) * inp_0_2_2;
    result2 += V4(-0.05472001, 0.11004032, -0.06848912, -0.052433632) * inp_0_0_0;
    result2 += V4(0.07194944, -0.05754198, 0.11013715, 0.004388367) * inp_0_1_0;
    result2 += V4(0.06442394, 0.0031591335, 0.043304957, -0.0030882147) * inp_0_2_0;
    result2 += V4(-0.17313306, 0.24899231, 0.28330398, 0.134953) * inp_0_0_1;
    result2 += V4(-0.264359, -0.6773203, -0.28650266, -0.05620836) * inp_0_1_1;
    result2 += V4(0.12131029, 0.10487222, -0.07395276, -0.042340226) * inp_0_2_1;
    result2 += V4(0.04348287, 0.12302039, -0.076906785, -0.0013286016) * inp_0_0_2;
    result2 += V4(0.18425512, 0.056919117, 0.043003965, 0.14221072) * inp_0_1_2;
    result2 += V4(-0.13485871, 0.008584932, 0.025013693, -0.11905144) * inp_0_2_2;
    result3 += V4(0.054048687, -0.12823541, 0.22114806, -0.097227745) * inp_0_0_0;
    result3 += V4(-0.15910593, 0.15280719, 0.33969763, 0.158814) * inp_0_1_0;
    result3 += V4(-0.010616162, -0.00083789544, 0.062508926, 0.06668837) * inp_0_2_0;
    result3 += V4(0.036678676, -0.04860102, 0.016965836, -0.19173586) * inp_0_0_1;
    result3 += V4(0.01301608, -0.13192666, -0.39674488, -0.0031523537) * inp_0_1_1;
    result3 += V4(0.05387914, 0.1256965, -0.17243183, 0.19979002) * inp_0_2_1;
    result3 += V4(-0.056761082, 0.17714313, -0.053538978, -0.08099346) * inp_0_0_2;
    result3 += V4(0.09195001, -0.09233287, -0.16082087, 0.021915846) * inp_0_1_2;
    result3 += V4(-0.023340184, -0.06604176, -0.02217975, 0.15662381) * inp_0_2_2;
    const ivec2 output_base = ivec2(gl_GlobalInvocationID) * ivec2(2, 2);
    if (ARTCNN_BIAS_LAST)
    {
        result0 += bias0;
        result1 += bias1;
        result2 += bias2;
        result3 += bias3;
    }
    imageStore(out_image, output_base + ivec2(0, 0), result0);
    imageStore(out_image, output_base + ivec2(1, 0), result1);
    imageStore(out_image, output_base + ivec2(0, 1), result2);
    imageStore(out_image, output_base + ivec2(1, 1), result3);
}
