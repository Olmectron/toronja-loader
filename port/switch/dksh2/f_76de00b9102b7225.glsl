#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
vec2 box_at(vec2 c, vec2 f) { vec2 to = c + f * 0.5, b = floor(to); return b - 0.5 + min((to - b) / f, vec2(1.0)); }
vec3 box_read(sampler2D t, vec2 c, vec2 lo, vec2 hi) {
    vec2 f = max(fwidth(c), vec2(1e-4)), n = clamp(ceil(f - 0.01), vec2(1.0), vec2(3.0)), g = f / n, size = vec2(textureSize(t, 0));
    vec3 sum = vec3(0.0);
    for (float y = 0.5; y < n.y; y += 1.0)
        for (float x = 0.5; x < n.x; x += 1.0) sum += textureLod(t, clamp(box_at(c - f * 0.5 + vec2(x, y) * g, g), lo, hi) / size, 0.0).rgb;
    return sum / (n.x * n.y);
}
layout(std140, binding = 2) uniform Present { ivec4 uP; int uS; };  // width, 240
void main() { FragColor = vec4(box_read(uTex, vUv * vec2(uP.xy), vec2(0.5), vec2(uP.xy) - 0.5), 1.0); }
