#version 440
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 corr;
    vec4 rect;
    vec4 uv;
    vec4 params0; // (plotWidthPx, plotHeightPx, storageWidth, texHeight)
    vec4 params1; // (offsetPx, halfWidthPx, float(channelCount), opacity)
    vec4 curveColors[32];
    vec4 curveTransform[32]; // (yScale, yBias, yRef, 0.0)
};
layout(binding = 1) uniform sampler2D spanTex;

void main()
{
    float plotWidthPx = params0.x;
    float plotHeightPx = params0.y;
    float storageWidth = params0.z;
    float texHeight = params0.w;
    float offsetPx = params1.x;
    float halfWidthPx = params1.y;
    int channelCount = int(params1.z + 0.5);
    float opacity = params1.w;

    float col = clamp(floor(v_uv.x * plotWidthPx), 0.0, max(0.0, plotWidthPx - 1.0));
    float py = floor(v_uv.y * plotHeightPx);
    float texU = (offsetPx + col + 0.5) / storageWidth;

    vec4 outColor = vec4(0.0);
    for (int i = 0; i < 32; ++i) {
        if (i >= channelCount)
            break;
        float v0 = (float(i * 2) + 0.5) / texHeight;
        float v1 = (float(i * 2 + 1) + 0.5) / texHeight;
        vec4 s01 = texture(spanTex, vec2(texU, v0));
        vec4 s23 = texture(spanTex, vec2(texU, v1));
        vec4 tr = curveTransform[i];
        float yScale = tr.x;
        float yBias = tr.y;
        float yRef = tr.z;
        float cov = 0.0;

        if (s01.x <= s01.y) {
            float a = (s01.x - yRef) * yScale + yBias;
            float b = (s01.y - yRef) * yScale + yBias;
            float top = max(0.0, min(a, b) - halfWidthPx);
            float bottom = min(plotHeightPx, max(a, b) + halfWidthPx);
            if (top < bottom)
                cov += clamp(min(bottom, py + 1.0) - max(top, py), 0.0, 1.0);
        }
        if (s01.z <= s01.w) {
            float a = (s01.z - yRef) * yScale + yBias;
            float b = (s01.w - yRef) * yScale + yBias;
            float top = max(0.0, min(a, b) - halfWidthPx);
            float bottom = min(plotHeightPx, max(a, b) + halfWidthPx);
            if (top < bottom)
                cov += clamp(min(bottom, py + 1.0) - max(top, py), 0.0, 1.0);
        }
        if (s23.x <= s23.y) {
            float a = (s23.x - yRef) * yScale + yBias;
            float b = (s23.y - yRef) * yScale + yBias;
            float top = max(0.0, min(a, b) - halfWidthPx);
            float bottom = min(plotHeightPx, max(a, b) + halfWidthPx);
            if (top < bottom)
                cov += clamp(min(bottom, py + 1.0) - max(top, py), 0.0, 1.0);
        }
        if (s23.z <= s23.w) {
            float a = (s23.z - yRef) * yScale + yBias;
            float b = (s23.w - yRef) * yScale + yBias;
            float top = max(0.0, min(a, b) - halfWidthPx);
            float bottom = min(plotHeightPx, max(a, b) + halfWidthPx);
            if (top < bottom)
                cov += clamp(min(bottom, py + 1.0) - max(top, py), 0.0, 1.0);
        }

        float avgCov = cov * 0.25;
        if (avgCov > 0.0) {
            vec4 src = curveColors[i] * avgCov;
            outColor = src + outColor * (1.0 - src.a);
        }
    }

    fragColor = outColor * opacity;
}
