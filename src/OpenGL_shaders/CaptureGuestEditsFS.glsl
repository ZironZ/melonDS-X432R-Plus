#version 140

uniform sampler2D Guest;
uniform usampler2D EditMask;
smooth in vec2 fTexcoord;
out vec4 oColor;

void main()
{
    ivec2 word = ivec2(fTexcoord * 256.0);
    uint mask = texelFetch(EditMask, ivec2(word.x >> 5, word.y), 0).r;
    if ((mask & (1u << uint(word.x & 31))) == 0u) discard;
    oColor = texelFetch(Guest, word, 0);
}
