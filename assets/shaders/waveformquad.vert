#version 440
// 示波器显卡绘制：一张贴图画成一个矩形(见 src/ui/waveformgpulayer.cpp)
layout(location = 0) in vec2 position;  // 单位正方形的角：(0,0) 左上 ~ (1,1) 右下
layout(location = 0) out vec2 v_uv;
layout(std140, binding = 0) uniform buf {
    mat4 corr;     // 各图形接口坐标系的差别(QRhi::clipSpaceCorrMatrix)
    vec4 rect;     // 矩形左上(x0, y0)、右下(x1, y1)，OpenGL 式裁剪坐标(y 朝上)
    vec4 uv;       // 贴图上取哪一块：左上(u0, v0)、右下(u1, v1)
    float opacity; // 整体透明度
};
void main()
{
    v_uv = mix(uv.xy, uv.zw, position);
    gl_Position = corr * vec4(mix(rect.xy, rect.zw, position), 0.0, 1.0);
}
