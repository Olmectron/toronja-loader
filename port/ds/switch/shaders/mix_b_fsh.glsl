#version 450
// The part of a DS screen's pixels that goes with the 3D's own alpha (mix_a_fsh.glsl's b)
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vSize;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uScreen;
layout(binding = 2) uniform sampler2D uAux;
void main() {
    ivec2 p = ivec2(vUv * vSize.xy);
    vec4 s = texelFetch(uScreen, p, 0), aux = texelFetch(uAux, p, 0);
    int mb = int(aux.a * 255.0 + 0.5), m = mb >> 5;
    float keep = m == 1 || m == 2 ? 1.0 - float(mb & 31) / 16.0 : 1.0;
    oColor = s.a < 0.99 && (int(s.a * 255.0 + 0.5) & 3) >= 2 ? vec4(aux.rgb, 1.0) * keep : vec4(0.0);
}
