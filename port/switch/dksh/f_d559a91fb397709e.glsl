#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
layout(std140, binding = 2) uniform Fsr { vec4 uA; ivec4 uQ; vec4 uR; vec4 uB; };
void main() {
    ivec2 n = ivec2(uR.xy) - 1, p = clamp(ivec2(vec2(vUv.x, 1.0 - vUv.y) * uR.xy), ivec2(0), n);
    ivec2 m = max(p - 1, ivec2(0)), q = min(p + 1, n);
    vec3 b = texelFetch(uTex, ivec2(p.x, m.y), 0).rgb, d = texelFetch(uTex, ivec2(m.x, p.y), 0).rgb, e = texelFetch(uTex, p, 0).rgb;
    vec3 f = texelFetch(uTex, ivec2(q.x, p.y), 0).rgb, h = texelFetch(uTex, ivec2(p.x, q.y), 0).rgb;
    vec3 lo = min(min(b, d), min(f, h)), hi = max(max(b, d), max(f, h));
    vec3 at_min = min(lo, e) / max(4.0 * hi, vec3(1e-5)), at_max = (1.0 - max(hi, e)) / min(4.0 * lo - 4.0, vec3(-1e-5));
    vec3 l3 = max(-at_min, at_max);
    float lobe = max(-0.1875, min(max(l3.r, max(l3.g, l3.b)), 0.0)) * uR.z;
    FragColor = vec4(((b + d + f + h) * lobe + e) / (4.0 * lobe + 1.0), 1.0);
}
