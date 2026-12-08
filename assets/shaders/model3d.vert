#version 440
// 3D 姿态显卡渲染顶点着色器（见 src/ui/model3dgpurenderer.cpp）
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in float partId;

layout(location = 0) out vec3 v_worldPos;
layout(location = 1) out vec3 v_worldNormal;
layout(location = 2) out vec4 v_baseColor;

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
    vec4 worldPos = model * vec4(position, 1.0);
    vec4 viewPos = view * worldPos;
    viewPos.xyz *= params.z;
    gl_Position = corrProj * viewPos;
    v_worldPos = worldPos.xyz;
    v_worldNormal = mat3(model) * normal;

    if (params.y > 0.5) {
        v_baseColor = edgeColor;
    } else if (partId < 0.5) {
        v_baseColor = color0;
    } else if (partId < 1.5) {
        v_baseColor = color1;
    } else if (partId < 2.5) {
        v_baseColor = color2;
    } else if (partId < 3.5) {
        v_baseColor = color3;
    } else {
        v_baseColor = color4;
    }
}
