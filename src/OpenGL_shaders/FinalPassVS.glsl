#version 140

in vec2 vPosition;

smooth out vec3 fTexcoord;

void main()
{
    gl_Position = vec4(vPosition, 0, 1);
    fTexcoord = (vPosition.xyy + 1) * vec3(0.5, 0.5, 0.375);
}
