#version 440
// 3D 姿态显卡渲染片元着色器（输出预乘透明度的 RGBA8，便于直接合成与抗锯齿）
layout(location = 0) in vec3 v_worldPos;
layout(location = 1) in vec3 v_worldNormal;
layout(location = 2) in vec4 v_baseColor;

layout(location = 0) out vec4 fragColor;

layout(std140, binding = 0) uniform buf {
    mat4 corrProj;    // offset 0
    mat4 view;        // offset 64
    mat4 model;       // offset 128
    vec4 cameraPos;   // offset 192
    vec4 lightDir;    // offset 208
    vec4 params;      // offset 224: x=doubleSided, y=isEdge, z=viewZScale, w=ambient
    vec4 color0;      // offset 240: Body
    vec4 color1;      // offset 256: Wing
    vec4 color2;      // offset 272: Accent
    vec4 color3;      // offset 288: Canopy
    vec4 color4;      // offset 304: Imported
    vec4 edgeColor;   // offset 320
};

void main()
{
    if (params.y > 0.5) {
        fragColor = vec4(v_baseColor.rgb * v_baseColor.a, v_baseColor.a);
        return;
    }

    vec3 n = normalize(v_worldNormal);
    if (params.x > 0.5 && dot(n, cameraPos.xyz - v_worldPos) < 0.0) {
        n = -n;
    }
    float diffuse = max(0.0, dot(n, lightDir.xyz));
    float brightness = params.w + (1.0 - params.w) * diffuse;
    fragColor = vec4(clamp(v_baseColor.rgb * brightness, 0.0, 1.0), 1.0);
}
