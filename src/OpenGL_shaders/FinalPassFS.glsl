#version 140

uniform sampler2D MainInputTexA;
uniform sampler2D MainInputTexB;
uniform sampler2DArray AuxInputTex;
uniform sampler2D MovieA, MovieB, MovieMetaA, MovieMetaB;
uniform sampler2DArray MovieObjA, MovieObjB;
uniform ivec4 MoviePlaneA, MoviePlaneB;
uniform bool uDecodeNativeAuxRGB555;
uniform bvec2 uFullColorInput;
uniform bvec2 uMoviePlaneColor;

layout(std140) uniform ubFinalPassConfig
{
    bvec4 uScreenSwap[48]; // one bool per scanline
    int uScaleFactor;
    int uAuxLayer;
    int uDispModeA;
    int uDispModeB;
    int uBrightModeA;
    int uBrightModeB;
    int uBrightFactorA;
    int uBrightFactorB;
    float uAuxColorFactor;
    int uCaptureRowOffset;
};

smooth in vec3 fTexcoord;

out vec4 oTopColor;
out vec4 oBottomColor;

ivec3 MasterBrightness(ivec3 color, int brightmode, int evy, int maximum)
{
    if (brightmode == 1)
    {
        // up
        color += (((maximum - color) * evy) >> 4);
    }
    else if (brightmode == 2)
    {
        // down
        color -= (((color * evy) + 0xF) >> 4);
    }

    return color;
}

ivec3 SampleMovie(ivec3 ordinary, sampler2D movie, sampler2D meta, sampler2DArray obj, ivec4 plane,
                  bool planeColor, inout bool fullColor)
{
    float y = fTexcoord.y * 192.0 - float(plane.y);
    if (plane.x == 0 || y < 0.0 || y >= float(plane.z)) return ordinary;
    ivec4 ownership = ivec4(round(texelFetch(meta, ivec2(fTexcoord.xy * vec2(256, 192)), 0) * 255.0));
    if (ownership.r != plane.x || (ownership.a >> 2) != 0) return ordinary;
    if (plane.x == 16)
    {
        ivec2 pixel = ivec2(fTexcoord.xy * vec2(256, 192));
        int winner = int(round(texelFetch(obj, ivec3(pixel, 2), 0).b * 255.0));
        if (winner != plane.w + (int(y) / 64) * 4 + pixel.x / 64) return ordinary;
    }
    vec3 rgb = texture(movie, vec2(fTexcoord.x, y / float(plane.z))).rgb * 255.0;
    fullColor = planeColor;
    return fullColor ? ivec3(round(rgb)) : ivec3(rgb) >> 2;
}

void main()
{
    vec4 mainSample = texture(MainInputTexA, fTexcoord.xy, 0) * 255.0;
    vec4 subSample = texture(MainInputTexB, fTexcoord.xy, 0) * 255.0;

    ivec3 output_main, output_sub;
    bool fullMain = uFullColorInput.x, fullSub = uFullColorInput.y;

    if (uDispModeA == 0)
    {
        // screen disabled (white)
        output_main = ivec3(63, 63, 63);
    }
    else if (uDispModeA == 1)
    {
        // BG/OBJ layers
        ivec3 base = fullMain ? ivec3(round(mainSample.rgb)) : ivec3(mainSample.rgb) >> 2;
        output_main = SampleMovie(base, MovieA, MovieMetaA, MovieObjA, MoviePlaneA, uMoviePlaneColor.x, fullMain);
    }
    else
    {
        // VRAM display / mainmem FIFO
        vec3 coord = vec3(fTexcoord.x, fTexcoord.z + float(uCaptureRowOffset) / 256.0, uAuxLayer);
        if (uAuxLayer < 0)
        {
            // Two consecutive 128-word capture rows make one LCD row.
            int allocation = -1 - uAuxLayer;
            float x = fTexcoord.x * 256.0;
            float y = coord.y * 256.0 - float(allocation & 3) * 64.0;
            coord = vec3(floor(mod(x, 128.0)) + 0.5, floor(y) * 2.0 + floor(x / 128.0) + 0.5, allocation);
            coord.xy /= 128.0;
        }
        vec3 aux = texture(AuxInputTex, coord).rgb;
        // Recover the stored five-bit code before expanding it. Truncating a
        // normalized RGB555 sample after multiplication can lose a six-bit level.
        output_main = uDecodeNativeAuxRGB555
            ? ivec3(round(aux * 31.0)) << 1
            : ivec3(aux * uAuxColorFactor);
        if (uAuxLayer < 0) output_main = (ivec3(aux * 255.0) >> 3) << 1;
    }

    if (uDispModeB == 0)
    {
        // screen disabled (white)
        output_sub = ivec3(63, 63, 63);
    }
    else
    {
        // BG/OBJ layers
        ivec3 base = fullSub ? ivec3(round(subSample.rgb)) : ivec3(subSample.rgb) >> 2;
        output_sub = SampleMovie(base, MovieB, MovieMetaB, MovieObjB, MoviePlaneB, uMoviePlaneColor.y, fullSub);
    }

    if (uDispModeA != 0)
        output_main = MasterBrightness(output_main, uBrightModeA, uBrightFactorA, fullMain ? 255 : 63);
    if (uDispModeB != 0)
        output_sub = MasterBrightness(output_sub, uBrightModeB, uBrightFactorB, fullSub ? 255 : 63);

    if (!fullMain) output_main = (output_main << 2) | (output_main >> 4);
    if (!fullSub) output_sub = (output_sub << 2) | (output_sub >> 4);

    int line = int(fTexcoord.y * 192);
    bool swapbit = uScreenSwap[line>>2][line&0x3];

    if (!swapbit)
    {
        oTopColor = vec4(vec3(output_sub) / 255.0, 1.0);
        oBottomColor = vec4(vec3(output_main) / 255.0, 1.0);
    }
    else
    {
        oTopColor = vec4(vec3(output_main) / 255.0, 1.0);
        oBottomColor = vec4(vec3(output_sub) / 255.0, 1.0);
    }
}
