#version 440
// 示波器显卡绘制的最后一步：三张贴图先按预乘透明度叠在一张中间贴图上，
// 这里换成不预乘的颜色交给 Qt 合成(Qt 按普通透明度把这一层叠到底下的控件上)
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
    vec4 c = texture(tex, v_uv);
    fragColor = c.a > 0.0 ? vec4(c.rgb / c.a, c.a) : vec4(0.0);
}
