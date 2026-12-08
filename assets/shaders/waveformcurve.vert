#version 440
layout(location = 0) in vec2 position;
layout(location = 0) out vec2 v_uv;
layout(std140, binding = 0) uniform buf {
    mat4 corr;
    vec4 rect;
    vec4 uv;
    vec4 params0;
    vec4 params1;
    vec4 curveColors[32];
    vec4 curveTransform[32];
};
void main()
{
    v_uv = mix(uv.xy, uv.zw, position);
    gl_Position = corr * vec4(mix(rect.xy, rect.zw, position), 0.0, 1.0);
}
