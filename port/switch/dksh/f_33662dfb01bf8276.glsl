#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
layout(std140, binding = 2) uniform Present { ivec4 uP; int uS; };  // width, 240
void main() {
    ivec2 p = clamp(ivec2(vUv * vec2(uP.xy)), ivec2(0), uP.xy - 1);
    FragColor = vec4(texelFetch(uTex, p, 0).rgb, 1.0);
}
