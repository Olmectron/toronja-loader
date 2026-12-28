#version 450
// a screen put together larger (screen_fsh.glsl), at the DS's own size: each pixel the mean of what is in it, for the filters' pixel()
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vSize;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uNow;
void main() {
    vec2 size = vec2(textureSize(uNow, 0)), k = size / vSize.xy, far = (0.5 - 0.5 / k) / vSize.xy;
    vec4 c = vec4(0.0);
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++) c += textureLod(uNow, vUv + vec2(float(x), float(y)) * far, 0.0);
    oColor = c / 9.0;
}
