#version 450
// the overlay (main.cpp's: frames a second, the loads, the menu): its own pixels' alpha, over the picture
layout(location = 0) in vec2 vUv;
layout(location = 1) in float vAlpha;
layout(location = 2) in float vHi;
layout(location = 0) out vec4 outColor;
layout(binding = 0) uniform sampler2D uOverlay;
void main() {
    vec4 c = texture(uOverlay, vUv);
    outColor = vec4(c.rgb, c.a * vAlpha);
}
