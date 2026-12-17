// SPDX-License-Identifier: GPL-3.0-or-later
#version 140

uniform sampler2D Current[3];
uniform sampler2D Previous[3];
uniform int PlaneCount;

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    if (texelFetch(Current[0], p, 0) != texelFetch(Previous[0], p, 0))
        return;
    if (PlaneCount == 3 &&
        (texelFetch(Current[1], p, 0) != texelFetch(Previous[1], p, 0) ||
         texelFetch(Current[2], p, 0) != texelFetch(Previous[2], p, 0)))
        return;
    discard;
}
