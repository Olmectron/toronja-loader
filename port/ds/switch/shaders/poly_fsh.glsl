#version 450
// a DS 3D polygon's pixel: the rendering engine's sums (gpu3d.cpp's render), in its 0-31 steps. Modes: 0 modulate, 1 decal,
// 2 toon (highlight when uMisc.y is set).
layout(location = 0) in vec4 vColor;
layout(location = 1) in vec2 vUv;
layout(location = 2) flat in vec2 vMode;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uTex;
layout(std140, binding = 0) uniform Engine {
    vec4 uToon[32];  // rgb 0-31
    vec4 uMisc;      // x: alpha test's reference (-1: off), y: highlight
};
void main() {
    vec3 c = vColor.rgb;
    float a = floor(vColor.a + 0.5);
    int mode = int(vMode.x + 0.5);
    if (vMode.y > 0.5) {
        vec4 t = texture(uTex, vUv);
        vec3 tc = floor(t.rgb * 31.0 + 0.5);
        float ta = floor(t.a * 31.0 + 0.5);
        if (mode == 1) {
            float k = ta / 31.0;
            c = tc * k + c * (1.0 - k);
        } else {
            if (mode == 2) {
                vec3 toon = uToon[int(clamp(c.r, 0.0, 31.0))].rgb;
                c = uMisc.y > 0.5 ? tc * c / 31.0 + toon : tc * toon / 31.0;
            } else {
                c = (tc + 1.0) * (c + 1.0) / 32.0 - 1.0;
            }
            a = floor(((ta + 1.0) * (a + 1.0) - 1.0) / 32.0);
        }
    } else if (mode == 2) {
        vec3 toon = uToon[int(clamp(c.r, 0.0, 31.0))].rgb;
        c = uMisc.y > 0.5 ? c + toon : toon;
    }
    if (a <= 0.0 || a <= uMisc.x) discard;
    oColor = vec4(clamp(c * 8.25 / 255.0, 0.0, 1.0), a / 31.0);
}
