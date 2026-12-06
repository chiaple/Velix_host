#version 440
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 corr;
    vec4 rect;
    vec4 uv;
    float opacity;
};
layout(binding = 1) uniform sampler2D tex;
void main()
{
    fragColor = texture(tex, v_uv) * opacity;  // 贴图是预乘透明度的
}
