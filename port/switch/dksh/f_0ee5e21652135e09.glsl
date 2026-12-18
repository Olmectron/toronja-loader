#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uTex;
void main() { oColor = vec4(texture(uTex, vUv).rgb, 1.0); }
