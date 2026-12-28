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
// out_w, out_h, flip, screen width (lines shown); the image's scale; the pixel and the line the screen starts at in the image
layout(std140, binding = 2) uniform Present { ivec4 uP; int uS; int uX; int uL; };
void main() {
    float fx = vUv.x * float(uP.w) + float(uL), fy = vUv.y * 240.0;  // the screen's pixel, in fractions (a line shows 240 pixels)
    float col = float(uX + 240) - fy;
    float y = uP.z != 0 ? float(uP.y) - fx : fx;
    float row = float(uP.y) - y, s = float(uS);
    vec2 lo = vec2(float(uX), float(uP.z != 0 ? uL : uP.y - uL - uP.w));  // the screen's own part of the image: nothing beside it is read
    lo = max(lo, vec2(0.0));
    vec2 hi = min(lo + vec2(240.0, float(uP.w)), vec2(uP.xy));
    FragColor = vec4(box_read(uTex, vec2(col, row) * s, lo * s + 0.5, hi * s - 0.5), 1.0);
}
