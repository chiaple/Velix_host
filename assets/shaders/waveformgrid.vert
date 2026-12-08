#version 440
layout(location = 0) in vec2 position;
layout(location = 1) in vec4 color;
layout(location = 0) out vec4 v_color;
layout(std140, binding = 0) uniform buf {
    mat4 corr;
    vec4 params; // (2.0 / targetWidth, -2.0 / targetHeight, 0, 0)
};
void main()
{
    v_color = color;
    vec2 ndc = vec2(position.x * params.x - 1.0, 1.0 + position.y * params.y);
    gl_Position = corr * vec4(ndc, 0.0, 1.0);
}
