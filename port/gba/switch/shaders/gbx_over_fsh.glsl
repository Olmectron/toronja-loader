#version 450
// what is laid over the picture (the menu, the frames a second): its own alpha
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vSize;
layout(location = 2) in vec4 vLook;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uOver;
void main() { oColor = texture(uOver, vUv); }
