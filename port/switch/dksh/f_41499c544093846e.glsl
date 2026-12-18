#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
void main() { FragColor = texelFetch(uTex, clamp(ivec2(vUv * vec2(1280.0, 720.0)), ivec2(0), ivec2(1279, 719)), 0); }
