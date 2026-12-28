#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
vec4 px(ivec2 p) { vec4 c = texelFetch(uTex, clamp(p, ivec2(0), ivec2(1279, 719)), 0); return vec4(c.rgb * c.a, c.a); }
void main() {
    vec2 c = vUv * vec2(1280.0, 720.0), f = clamp(fwidth(c), vec2(1e-4), vec2(1.0)), to = c + f * 0.5, b = floor(to);
    vec2 s = b - 1.0 + min((to - b) / f, vec2(1.0)), i = floor(s + 0.001), t = clamp(s - i, vec2(0.0), vec2(1.0));
    ivec2 p = ivec2(i);
    FragColor = mix(mix(px(p), px(p + ivec2(1, 0)), t.x), mix(px(p + ivec2(0, 1)), px(p + ivec2(1, 1)), t.x), t.y);
}
